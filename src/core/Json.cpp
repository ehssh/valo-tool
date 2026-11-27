#include "Json.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{
    struct Parser
    {
        const std::string& s;
        size_t             i = 0;
        std::string&       err;

        bool Fail(const char* what)
        {
            int line = 1;
            for (size_t k = 0; k < i && k < s.size(); k++)
                if (s[k] == '\n') line++;
            err = std::string(what) + " (line " + std::to_string(line) + ")";
            return false;
        }

        void SkipSpaceAndComments()
        {
            for (;;) {
                while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
                    i++;
                if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/') {
                    while (i < s.size() && s[i] != '\n') i++;
                    continue;
                }
                if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '*') {
                    const size_t end = s.find("*/", i + 2);
                    i = (end == std::string::npos) ? s.size() : end + 2;
                    continue;
                }
                return;
            }
        }

        bool String(std::string& out)
        {
            if (i >= s.size() || s[i] != '"') return Fail("expected a \"string\"");
            i++;
            out.clear();
            while (i < s.size() && s[i] != '"') {
                char c = s[i++];
                if (c == '\\' && i < s.size()) {
                    const char e = s[i++];
                    switch (e) {
                    case 'n': c = '\n'; break;
                    case 't': c = '\t'; break;
                    case 'r': c = '\r'; break;
                    default:  c = e;    break;   /* \" \\ \/ */
                    }
                }
                if (c == '\n') return Fail("line break inside a string");
                out += c;
            }
            if (i >= s.size()) return Fail("string is not closed");
            i++;
            return true;
        }

        bool Value(Json::Value& v)
        {
            if (i >= s.size()) return Fail("value missing");
            const char c = s[i];
            if (c == '"') {
                v.type = Json::Value::Type::String;
                return String(v.str);
            }
            if (s.compare(i, 4, "true") == 0)  { i += 4; v.type = Json::Value::Type::Bool; v.b = true;  return true; }
            if (s.compare(i, 5, "false") == 0) { i += 5; v.type = Json::Value::Type::Bool; v.b = false; return true; }
            if (s.compare(i, 4, "null") == 0)  { i += 4; v.type = Json::Value::Type::Null;              return true; }

            /* number - plain JSON numbers, plus 0x hex for convenience */
            const size_t start = i;
            while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '.' || s[i] == '-' || s[i] == '+'))
                i++;
            if (i == start) return Fail("unexpected character");
            v.type = Json::Value::Type::Number;
            v.str  = s.substr(start, i - start);
            char* end = nullptr;
            const bool hex = v.str.size() > 2 && v.str[0] == '0' && (v.str[1] == 'x' || v.str[1] == 'X');
            v.num = hex ? (double)strtoull(v.str.c_str(), &end, 16) : strtod(v.str.c_str(), &end);
            if (!end || *end != '\0') return Fail("bad number");
            return true;
        }

        bool Object(Json::Object& out)
        {
            SkipSpaceAndComments();
            if (i >= s.size() || s[i] != '{') return Fail("file must start with {");
            i++;
            for (;;) {
                SkipSpaceAndComments();
                if (i >= s.size()) return Fail("missing closing }");
                if (s[i] == '}') { i++; break; }

                std::string key;
                if (!String(key)) return false;
                SkipSpaceAndComments();
                if (i >= s.size() || s[i] != ':') return Fail("expected : after the key");
                i++;
                SkipSpaceAndComments();
                Json::Value v;
                if (!Value(v)) return false;
                if (out.count(key)) return Fail(("key \"" + key + "\" appears twice").c_str());
                out[key] = std::move(v);

                SkipSpaceAndComments();
                if (i < s.size() && s[i] == ',') { i++; continue; }
                if (i < s.size() && s[i] == '}') { i++; break; }
                return Fail("expected , or }");
            }
            SkipSpaceAndComments();
            if (i != s.size()) return Fail("text after the closing }");
            return true;
        }
    };
}

namespace Json
{
    bool Parse(const std::string& text, Object& out, std::string& error)
    {
        out.clear();
        Parser p{ text, 0, error };
        /* skip a UTF-8 BOM (Notepad adds one) */
        if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
            p.i = 3;
        return p.Object(out);
    }

    bool ReadFile(const std::wstring& path, std::string& out)
    {
        std::ifstream f(std::filesystem::path(path), std::ios::binary);
        if (!f.is_open()) return false;
        std::ostringstream ss;
        ss << f.rdbuf();
        out = ss.str();
        return true;
    }
}
