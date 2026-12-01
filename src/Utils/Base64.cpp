#include "Base64.h"
#include <cctype>
#include <cstdint>

static inline int b64val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

Base64Result decodeBase64Checked(const std::string& in)
{
    Base64Result result;
    std::vector<int> values;
    int padding = 0;
    bool seenPadding = false;

    for (unsigned char c : in)
    {
        if (std::isspace(c))
            continue;
        if (c == '=')
        {
            seenPadding = true;
            if (++padding > 2)
                return result;
            continue;
        }
        if (seenPadding)
            return result;
        const int value = b64val(c);
        if (value < 0)
            return result;
        values.push_back(value);
    }

    if (values.empty() && padding == 0)
    {
        result.ok = true;
        return result;
    }
    if (padding == 0)
    {
        if (values.size() % 4 != 0)
            return result;
    }
    else if (padding == 1)
    {
        if (values.size() % 4 != 3)
            return result;
    }
    else if (values.size() % 4 != 2)
    {
        return result;
    }

    std::uint32_t val = 0;
    int valb = -8;
    for (int value : values)
    {
        val = (val << 6) + static_cast<std::uint32_t>(value);
        valb += 6;
        if (valb >= 0)
        {
            result.data.push_back(static_cast<unsigned char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    result.ok = true;
    return result;
}

std::vector<unsigned char> decodeBase64(const std::string& in)
{
    auto decoded = decodeBase64Checked(in);
    if (!decoded.ok)
        return {};
    return std::move(decoded.data);
}
