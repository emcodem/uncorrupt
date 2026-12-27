// Writes JSON, which is all the program needs: what the page says comes as lines of text.
#pragma once
#include <charconv>
#include <cmath>
#include <string>

class Json {
public:
    static Json object() { return Json('{'); }
    static Json array() { return Json('['); }
    Json &set(const char *name, const std::string &v) { return member(name, quoted(v)); }
    Json &set(const char *name, const char *v) { return member(name, quoted(v)); }
    Json &set(const char *name, const Json &v) { return member(name, v.text()); }
    Json &set(const char *name, double v) { return member(name, number(v)); }
    Json &set(const char *name, int v) { return member(name, std::to_string(v)); }
    Json &set(const char *name, bool v) { return member(name, v ? "true" : "false"); }
    void push(const Json &v) { next(); s += v.text(); }
    std::string text() const { return s + (s[0] == '{' ? '}' : ']'); }
private:
    explicit Json(char open) : s(1, open) {}
    void next() { if (s.size() > 1) s += ','; }
    Json &member(const char *name, const std::string &v) { next(); s += quoted(name) + ':' + v; return *this; }
    static std::string number(double v)
    {
        char b[32];
        return std::isfinite(v) ? std::string(b, std::to_chars(b, b + sizeof b, v).ptr) : "null";
    }
    static std::string quoted(const std::string &v)
    {
        std::string out = "\"";
        for (const char c : v) {
            if (c == '"' || c == '\\') (out += '\\') += c;
            else if (static_cast<unsigned char>(c) < 32) ((out += "\\u00") += "01"[c >> 4]) += "0123456789abcdef"[c & 15];
            else out += c;
        }
        return out + '"';
    }
    std::string s;
};
