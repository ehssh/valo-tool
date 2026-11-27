#pragma once
#include <map>
#include <string>

/*
 *  Parser for the flat config files (offsets.json, settings.json):
 *      { "key": "0x1D8", "other": 12.5, "flag": true }
 *  One object, no nesting. Lenient where it is harmless: // and block comments and trailing
 *  commas are accepted. Anything else that isn't understood is an error with a line number,
 *  so a typo can't silently turn into a default value.
 */
namespace Json
{
    struct Value
    {
        enum class Type { String, Number, Bool, Null } type = Type::Null;
        std::string str;      /* String: the text. Number: the original text, e.g. "0x1D8" */
        double      num = 0;
        bool        b   = false;
    };

    using Object = std::map<std::string, Value>;

    /* false + `error` filled on a syntax error */
    bool Parse(const std::string& text, Object& out, std::string& error);

    /* reads a whole file; false if it can't be opened */
    bool ReadFile(const std::wstring& path, std::string& out);
}
