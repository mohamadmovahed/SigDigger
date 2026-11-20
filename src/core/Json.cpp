// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace sd {

namespace {

const Json& nullJson() {
    static const Json n;
    return n;
}

class Parser {
public:
    explicit Parser(const std::string& t) : s(t) {}

    Json parseDocument() {
        Json v = value();
        ws();
        if (i != s.size()) {
            fail("unexpected text after the value");
        }
        return v;
    }

private:
    [[noreturn]] void fail(const std::string& what) {
        throw std::runtime_error("JSON: " + what + " at offset " + std::to_string(i));
    }
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) {
            ++i;
        }
    }
    bool take(char c) {
        ws();
        if (i < s.size() && s[i] == c) {
            ++i;
            return true;
        }
        return false;
    }
    void expect(char c) {
        if (!take(c)) {
            fail(std::string("expected '") + c + "'");
        }
    }
    bool literal(const char* word) {
        const std::string w(word);
        if (s.compare(i, w.size(), w) == 0) {
            i += w.size();
            return true;
        }
        return false;
    }

    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    unsigned hex4() {
        if (i + 4 > s.size()) {
            fail("bad \\u escape");
        }
        unsigned v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else fail("bad \\u escape");
        }
        return v;
    }

    std::string string() {
        expect('"');
        std::string out;
        while (true) {
            if (i >= s.size()) {
                fail("unterminated string");
            }
            const char c = s[i++];
            if (c == '"') {
                return out;
            }
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= s.size()) {
                fail("unterminated string");
            }
            const char e = s[i++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                    i += 2;
                    const unsigned lo = hex4();
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                appendUtf8(out, cp);
                break;
            }
            default: fail("bad escape");
            }
        }
    }

    Json value() {
        ws();
        if (i >= s.size()) {
            fail("unexpected end");
        }
        const char c = s[i];
        if (c == '{') {
            ++i;
            Json::Object o;
            if (take('}')) {
                return Json(std::move(o));
            }
            do {
                ws();
                std::string key = string();
                expect(':');
                o.emplace_back(std::move(key), value());
            } while (take(','));
            expect('}');
            return Json(std::move(o));
        }
        if (c == '[') {
            ++i;
            Json::Array a;
            if (take(']')) {
                return Json(std::move(a));
            }
            do {
                a.push_back(value());
            } while (take(','));
            expect(']');
            return Json(std::move(a));
        }
        if (c == '"') {
            return Json(string());
        }
        if (literal("true")) return Json(true);
        if (literal("false")) return Json(false);
        if (literal("null")) return Json();
        // number
        const char* begin = s.c_str() + i;
        char* end = nullptr;
        const double d = std::strtod(begin, &end);
        if (end == begin) {
            fail("unexpected character");
        }
        i += static_cast<std::size_t>(end - begin);
        return Json(d);
    }

    const std::string& s;
    std::size_t i = 0;
};

void escape(std::string& out, const std::string& str) {
    out += '"';
    for (const char ch : str) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += ch;
            }
        }
    }
    out += '"';
}

} // namespace

const Json& Json::operator[](const std::string& key) const {
    if (m_type == Type::Object) {
        for (const auto& [k, v] : m_object) {
            if (k == key) {
                return v;
            }
        }
    }
    return nullJson();
}

bool Json::contains(const std::string& key) const {
    if (m_type != Type::Object) {
        return false;
    }
    for (const auto& kv : m_object) {
        if (kv.first == key) {
            return true;
        }
    }
    return false;
}

Json& Json::set(const std::string& key, Json value) {
    if (m_type != Type::Object) {
        *this = Json(Object{});
    }
    for (auto& [k, v] : m_object) {
        if (k == key) {
            v = std::move(value);
            return v;
        }
    }
    m_object.emplace_back(key, std::move(value));
    return m_object.back().second;
}

void Json::push(Json value) {
    if (m_type != Type::Array) {
        *this = Json(Array{});
    }
    m_array.push_back(std::move(value));
}

Json Json::parse(const std::string& text, std::string* error) {
    try {
        return Parser(text).parseDocument();
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }
        return {};
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

void Json::dumpTo(std::string& out, int indent, int level) const {
    const auto newline = [&](int lvl) {
        if (indent > 0) {
            out += '\n';
            out.append(static_cast<std::size_t>(indent * lvl), ' ');
        }
    };
    switch (m_type) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += m_bool ? "true" : "false"; break;
    case Type::Number: {
        if (!std::isfinite(m_number)) {
            out += "null";
        } else if (std::abs(m_number) < 9.0e15 && m_number == std::floor(m_number)) {
            out += std::to_string(static_cast<long long>(m_number));
        } else {
            char buf[40];
            std::snprintf(buf, sizeof buf, "%.17g", m_number);
            out += buf;
        }
        break;
    }
    case Type::String: escape(out, m_string); break;
    case Type::Array:
        out += '[';
        for (std::size_t k = 0; k < m_array.size(); ++k) {
            if (k) out += ',';
            newline(level + 1);
            m_array[k].dumpTo(out, indent, level + 1);
        }
        if (!m_array.empty()) newline(level);
        out += ']';
        break;
    case Type::Object:
        out += '{';
        for (std::size_t k = 0; k < m_object.size(); ++k) {
            if (k) out += ',';
            newline(level + 1);
            escape(out, m_object[k].first);
            out += indent > 0 ? ": " : ":";
            m_object[k].second.dumpTo(out, indent, level + 1);
        }
        if (!m_object.empty()) newline(level);
        out += '}';
        break;
    }
}

} // namespace sd
