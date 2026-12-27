#pragma once
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

/**
 * A small JSON reader for the map catalogs (Contournado's lists, OpenFreeMap's TileJSON): the whole text in,
 * a tree out. Numbers are doubles; \u escapes become UTF-8.
 */
namespace minijson
{
struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Value> items;
    std::map<std::string, Value> fields;

    const Value &operator[](const char *key) const
    {
        static const Value none;
        auto it = fields.find(key);
        return it == fields.end() ? none : it->second;
    }
    const Value &at(size_t i) const
    {
        static const Value none;
        return i < items.size() ? items[i] : none;
    }
    size_t size(void) const { return type == Array ? items.size() : fields.size(); }
    const std::string &str(void) const { return text; }
    double num(double fallback = 0) const { return type == Number ? number : fallback; }
};

class Parser
{
  public:
    explicit Parser(const std::string &text) : p(text.c_str()), end(text.c_str() + text.size()) {}
    bool parse(Value &out)
    {
        if (!value(out, 0))
            return false;
        space();
        return p == end;
    }

  private:
    const char *p, *end;
    // a text of many tiny values ("[0,0,0,...") would make a tree many times its size: no list read here
    // comes near this many values
    static constexpr size_t c_mostValues = 20000;
    size_t values = 0;
    void space(void)
    {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
            p++;
    }
    bool literal(const char *word)
    {
        size_t n = 0;
        while (word[n])
            n++;
        if ((size_t)(end - p) < n)
            return false;
        for (size_t i = 0; i < n; i++)
            if (p[i] != word[i])
                return false;
        p += n;
        return true;
    }
    bool string(std::string &out)
    {
        if (p >= end || *p != '"')
            return false;
        p++;
        while (p < end && *p != '"') {
            if (*p == '\\') {
                if (++p >= end)
                    return false;
                switch (*p) {
                case 'n':
                    out += '\n';
                    break;
                case 't':
                    out += '\t';
                    break;
                case 'r':
                case 'b':
                case 'f':
                    break;
                case 'u': {
                    if (end - p < 5)
                        return false;
                    uint32_t code = (uint32_t)strtoul(std::string(p + 1, 4).c_str(), nullptr, 16);
                    p += 4;
                    // a character past the first 65536 comes as two of these
                    if (code >= 0xD800 && code < 0xDC00 && end - p > 6 && p[1] == '\\' && p[2] == 'u') {
                        const uint32_t low = (uint32_t)strtoul(std::string(p + 3, 4).c_str(), nullptr, 16);
                        if (low >= 0xDC00 && low < 0xE000) {
                            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                            p += 6;
                        }
                    }
                    if (!code || (code >= 0xD800 && code < 0xE000)) {
                        out += '?';
                    } else if (code < 0x80) {
                        out += (char)code;
                    } else {
                        if (code >= 0x10000)
                            out += (char)(0xF0 | code >> 18);
                        if (code >= 0x800)
                            out += (char)(code >= 0x10000 ? 0x80 | (code >> 12 & 0x3F) : 0xE0 | code >> 12);
                        out += (char)(code >= 0x800 ? 0x80 | (code >> 6 & 0x3F) : 0xC0 | code >> 6);
                        out += (char)(0x80 | (code & 0x3F));
                    }
                    break;
                }
                default:
                    out += *p;
                }
                p++;
            } else {
                out += *p++;
            }
        }
        if (p >= end)
            return false;
        p++;
        return true;
    }
    bool value(Value &out, int depth)
    {
        if (depth > 32 || ++values > c_mostValues)
            return false;
        space();
        if (p >= end)
            return false;
        if (*p == '{') {
            out.type = Value::Object;
            p++;
            space();
            if (p < end && *p == '}') {
                p++;
                return true;
            }
            for (;;) {
                space();
                std::string key;
                if (!string(key))
                    return false;
                space();
                if (p >= end || *p != ':')
                    return false;
                p++;
                if (!value(out.fields[key], depth + 1))
                    return false;
                space();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}') {
                    p++;
                    return true;
                }
                return false;
            }
        }
        if (*p == '[') {
            out.type = Value::Array;
            p++;
            space();
            if (p < end && *p == ']') {
                p++;
                return true;
            }
            for (;;) {
                out.items.emplace_back();
                if (!value(out.items.back(), depth + 1))
                    return false;
                space();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']') {
                    p++;
                    return true;
                }
                return false;
            }
        }
        if (*p == '"') {
            out.type = Value::String;
            return string(out.text);
        }
        if (literal("true")) {
            out.type = Value::Bool;
            out.boolean = true;
            return true;
        }
        if (literal("false")) {
            out.type = Value::Bool;
            return true;
        }
        if (literal("null"))
            return true;
        char *after = nullptr;
        out.number = strtod(p, &after);
        if (!after || after == p || after > end)
            return false;
        out.type = Value::Number;
        p = after;
        return true;
    }
};

inline bool parse(const std::string &text, Value &out)
{
    out = Value();
    return Parser(text).parse(out);
}
} // namespace minijson
