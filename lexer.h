#pragma once

#include <string>
#include <vector>
#include <stdexcept>
#include <cctype>
#include <algorithm>

enum class TK {
    INT_LIT, STR_LIT, NULL_LIT,
    IDENT,
    CREATE, DROP, USE, DATABASE, TABLE,
    INSERT, INTO, VALUE, VALUES, UPDATE, SET,
    DELETE, FROM, SELECT, WHERE, AS,
    BETWEEN, LIKE, AND, OR, NOT_NULL, INDEXED, DEFAULT,
    INT_TYPE, STRING_TYPE,
    REVERT,
    SUM, COUNT, AVG,
    EQ, NEQ, LT, GT, LE, GE,
    LPAREN, RPAREN, COMMA, SEMI, STAR, DOT, ASSIGN,
    END
};

struct Token {
    TK kind;
    std::string val;
    int line = 1;
};

class Lexer {
    std::string src;
    size_t pos = 0;
    int line = 1;

    char peek(int off = 0) const {
        size_t p = pos + off;
        return p < src.size() ? src[p] : '\0';
    }

    char advance() {
        char c = src[pos++];
        if (c == '\n') line++;
        return c;
    }

    void skip_ws() {
        while (pos < src.size()) {
            char c = peek();
            if (std::isspace((unsigned char)c)) {
                advance();
                continue;
            }

            if (c == '-' && peek(1) == '-') {
                while (pos < src.size() && peek() != '\n') advance();
                continue;
            }

            if (c == '#' || (c == '/' && peek(1) == '/')) {
                while (pos < src.size() && peek() != '\n') advance();
                continue;
            }
            break;
        }
    }

    static std::string to_upper(std::string s) {
        for (auto& c : s) {
            c = (char)std::toupper((unsigned char)c);
        }
        return s;
    }

    static TK kw(const std::string& u) {
        if (u == "CREATE")   return TK::CREATE;
        if (u == "DROP")     return TK::DROP;
        if (u == "USE")      return TK::USE;
        if (u == "DATABASE") return TK::DATABASE;
        if (u == "TABLE")    return TK::TABLE;
        if (u == "INSERT")   return TK::INSERT;
        if (u == "INTO")     return TK::INTO;
        if (u == "VALUE")    return TK::VALUE;
        if (u == "VALUES")   return TK::VALUES;
        if (u == "UPDATE")   return TK::UPDATE;
        if (u == "SET")      return TK::SET;
        if (u == "DELETE")   return TK::DELETE;
        if (u == "FROM")     return TK::FROM;
        if (u == "SELECT")   return TK::SELECT;
        if (u == "WHERE")    return TK::WHERE;
        if (u == "AS")       return TK::AS;
        if (u == "BETWEEN")  return TK::BETWEEN;
        if (u == "LIKE")     return TK::LIKE;
        if (u == "AND")      return TK::AND;
        if (u == "OR")       return TK::OR;
        if (u == "NOT_NULL") return TK::NOT_NULL;
        if (u == "INDEXED")  return TK::INDEXED;
        if (u == "DEFAULT")  return TK::DEFAULT;
        if (u == "INT")      return TK::INT_TYPE;
        if (u == "STRING")   return TK::STRING_TYPE;
        if (u == "NULL")     return TK::NULL_LIT;
        if (u == "REVERT")   return TK::REVERT;
        if (u == "SUM")      return TK::SUM;
        if (u == "COUNT")    return TK::COUNT;
        if (u == "AVG")      return TK::AVG;
        return TK::IDENT;
    }

public:
    explicit Lexer(std::string s) : src(std::move(s)) {}

    std::vector<Token> tokenize() {
        std::vector<Token> toks;
        while (true) {
            skip_ws();
            if (pos >= src.size()) {
                toks.push_back({TK::END, "", line});
                break;
            }

            char c = peek();
            int l = line;

            if (c == '"') {
                advance();
                std::string val;
                while (pos < src.size() && peek() != '"') {
                    char ch = advance();
                    if (ch == '\\') {
                        char esc = advance();
                        if (esc == 'n') val += '\n';
                        else if (esc == 't') val += '\t';
                        else if (esc == 'r') val += '\r';
                        else val += esc;
                    } else {
                        val += ch;
                    }
                }
                if (pos >= src.size()) {
                    throw std::runtime_error("Unterminated string literal");
                }
                advance();
                toks.push_back({TK::STR_LIT, val, l});
                continue;
            }

            if (std::isdigit((unsigned char)c) ||
                (c == '-' && pos + 1 < src.size() && std::isdigit((unsigned char)peek(1))))
            {
                std::string num;
                if (c == '-') {
                    num += advance();
                }
                while (pos < src.size() && std::isdigit((unsigned char)peek())) {
                    num += advance();
                }
                toks.push_back({TK::INT_LIT, num, l});
                continue;
            }

            if (std::isalpha((unsigned char)c) || c == '_') {
                std::string word;
                while (pos < src.size() && (std::isalnum((unsigned char)peek()) || peek() == '_')) {
                    word += advance();
                }
                std::string upper = to_upper(word);
                TK k = kw(upper);
                toks.push_back({k, (k == TK::IDENT) ? word : upper, l});
                continue;
            }

            if (c == '=') {
                advance();
                if (peek() == '=') {
                    advance();
                    toks.push_back({TK::EQ, "==", l});
                } else {
                    toks.push_back({TK::ASSIGN, "=", l});
                }
                continue;
            }

            if (c == '!') {
                advance();
                if (peek() == '=') {
                    advance();
                    toks.push_back({TK::NEQ, "!=", l});
                } else {
                    throw std::runtime_error(std::string("Unexpected character: !") + c);
                }
                continue;
            }

            if (c == '<') {
                advance();
                if (peek() == '=') {
                    advance();
                    toks.push_back({TK::LE, "<=", l});
                } else {
                    toks.push_back({TK::LT, "<", l});
                }
                continue;
            }

            if (c == '>') {
                advance();
                if (peek() == '=') {
                    advance();
                    toks.push_back({TK::GE, ">=", l});
                } else {
                    toks.push_back({TK::GT, ">", l});
                }
                continue;
            }

            advance();
            switch (c) {
                case '(': toks.push_back({TK::LPAREN, "(", l}); break;
                case ')': toks.push_back({TK::RPAREN, ")", l}); break;
                case ',': toks.push_back({TK::COMMA, ",", l}); break;
                case ';': toks.push_back({TK::SEMI, ";", l}); break;
                case '*': toks.push_back({TK::STAR, "*", l}); break;
                case '.': toks.push_back({TK::DOT, ".", l}); break;
                default:
                    throw std::runtime_error(std::string("Unexpected character: ") + c);
            }
        }
        return toks;
    }
};