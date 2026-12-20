// Tiny JSON reader, just enough for roles.json (objects, arrays, numbers, strings).
// Kept dependency-free so the brain engine can be built and tested outside Geode.
#pragma once
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace mj {

struct Value {
    enum Type { Null, Num, Str, Arr, Obj } type = Null;
    double num = 0;
    std::string str;
    std::vector<Value> arr;
    std::map<std::string, Value> obj;

    const Value& operator[](const std::string& k) const {
        static const Value nil;
        auto it = obj.find(k);
        return it == obj.end() ? nil : it->second;
    }
    bool has(const std::string& k) const { return obj.count(k) > 0; }

    template <class T>
    std::vector<T> numbers() const {
        std::vector<T> out;
        out.reserve(arr.size());
        for (auto& v : arr) out.push_back(static_cast<T>(v.num));
        return out;
    }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}
    bool parse(Value& out) {
        ws();
        if (!value(out)) return false;
        ws();
        return true;
    }

private:
    const std::string& s_;
    size_t p_ = 0;

    void ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) ++p_;
    }
    bool value(Value& v) {
        if (p_ >= s_.size()) return false;
        char c = s_[p_];
        if (c == '{') return object(v);
        if (c == '[') return array(v);
        if (c == '"') { v.type = Value::Str; return string(v.str); }
        if (c == 't' && s_.compare(p_, 4, "true") == 0) { p_ += 4; v.type = Value::Num; v.num = 1; return true; }
        if (c == 'f' && s_.compare(p_, 5, "false") == 0) { p_ += 5; v.type = Value::Num; v.num = 0; return true; }
        if (c == 'n' && s_.compare(p_, 4, "null") == 0) { p_ += 4; v.type = Value::Null; return true; }
        char* end = nullptr;
        v.num = std::strtod(s_.c_str() + p_, &end);
        if (end == s_.c_str() + p_) return false;
        p_ = static_cast<size_t>(end - s_.c_str());
        v.type = Value::Num;
        return true;
    }
    bool string(std::string& out) {
        ++p_;  // opening quote
        out.clear();
        while (p_ < s_.size() && s_[p_] != '"') {
            if (s_[p_] == '\\' && p_ + 1 < s_.size()) ++p_;
            out.push_back(s_[p_++]);
        }
        if (p_ >= s_.size()) return false;
        ++p_;
        return true;
    }
    bool array(Value& v) {
        v.type = Value::Arr;
        ++p_;
        ws();
        if (p_ < s_.size() && s_[p_] == ']') { ++p_; return true; }
        while (true) {
            ws();
            v.arr.emplace_back();
            if (!value(v.arr.back())) return false;
            ws();
            if (p_ >= s_.size()) return false;
            if (s_[p_] == ',') { ++p_; continue; }
            if (s_[p_] == ']') { ++p_; return true; }
            return false;
        }
    }
    bool object(Value& v) {
        v.type = Value::Obj;
        ++p_;
        ws();
        if (p_ < s_.size() && s_[p_] == '}') { ++p_; return true; }
        while (true) {
            ws();
            std::string key;
            if (p_ >= s_.size() || s_[p_] != '"' || !string(key)) return false;
            ws();
            if (p_ >= s_.size() || s_[p_] != ':') return false;
            ++p_;
            ws();
            if (!value(v.obj[key])) return false;
            ws();
            if (p_ >= s_.size()) return false;
            if (s_[p_] == ',') { ++p_; continue; }
            if (s_[p_] == '}') { ++p_; return true; }
            return false;
        }
    }
};

inline bool parse(const std::string& text, Value& out) {
    Parser p(text);
    return p.parse(out);
}

}  // namespace mj
