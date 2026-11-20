// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal JSON value, parser and writer for the Qt-free core (SigMF metadata).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sd {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>; // keeps key order

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool b) : m_type(Type::Bool), m_bool(b) {}
    Json(double d) : m_type(Type::Number), m_number(d) {}
    Json(int i) : m_type(Type::Number), m_number(i) {}
    Json(std::int64_t i) : m_type(Type::Number), m_number(static_cast<double>(i)) {}
    Json(std::uint64_t i) : m_type(Type::Number), m_number(static_cast<double>(i)) {}
    Json(const char* s) : m_type(Type::String), m_string(s) {}
    Json(std::string s) : m_type(Type::String), m_string(std::move(s)) {}
    Json(Array a) : m_type(Type::Array), m_array(std::move(a)) {}
    Json(Object o) : m_type(Type::Object), m_object(std::move(o)) {}

    Type type() const { return m_type; }
    bool isNull() const { return m_type == Type::Null; }
    bool isNumber() const { return m_type == Type::Number; }
    bool isString() const { return m_type == Type::String; }
    bool isArray() const { return m_type == Type::Array; }
    bool isObject() const { return m_type == Type::Object; }

    bool toBool(bool fallback = false) const { return m_type == Type::Bool ? m_bool : fallback; }
    double toNumber(double fallback = 0.0) const { return m_type == Type::Number ? m_number : fallback; }
    std::string toString(const std::string& fallback = {}) const { return m_type == Type::String ? m_string : fallback; }
    const Array& array() const { return m_array; }
    const Object& object() const { return m_object; }

    /// Member of an object (a Null value when missing or not an object).
    const Json& operator[](const std::string& key) const;
    bool contains(const std::string& key) const;
    /// Sets or replaces a member (turns a Null value into an object).
    Json& set(const std::string& key, Json value);
    /// Appends to an array (turns a Null value into an array).
    void push(Json value);

    /// Parses text; returns a Null value and fills `error` on failure.
    static Json parse(const std::string& text, std::string* error = nullptr);
    std::string dump(int indent = 2) const;

private:
    void dumpTo(std::string& out, int indent, int level) const;

    Type m_type = Type::Null;
    bool m_bool = false;
    double m_number = 0.0;
    std::string m_string;
    Array m_array;
    Object m_object;
};

} // namespace sd
