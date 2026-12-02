#include "Base64.h"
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

static Base64Result decodeChecked(const std::string& in, bool strict)
{
    Base64Result result;
    size_t values = 0;
    unsigned padding = 0;

    // Validate before allocating output. Keep only a count, not a second copy
    // of the encoded data (an int per sextet used several times its size).
    for (unsigned char c : in)
    {
        const int value = b64val(c);
        if (value >= 0)
        {
            if (padding != 0)
                return result;
            ++values; // bounded by in.size()
            continue;
        }
        if (c == '=')
        {
            if (++padding > 2)
                return result;
            continue;
        }
        if (strict)
            return result;
    }

    if (padding == 0)
    {
        if (values % 4 != 0)
            return result;
    }
    else if (padding == 1)
    {
        if (values % 4 != 3)
            return result;
    }
    else if (values % 4 != 2)
    {
        return result;
    }

    // Divide first to avoid overflow. The full size is never above values.
    const size_t size = (values / 4) * 3 + (padding == 0 ? 0 : 3 - padding);
    if (size > result.data.max_size())
        return result;
    result.data.reserve(size);
    std::uint32_t val = 0;
    int valb = -8;
    for (unsigned char c : in)
    {
        const int rawValue = b64val(c);
        if (rawValue < 0)
            continue;
        const uint8_t value = static_cast<uint8_t>(rawValue);
        val = (val << 6) + value;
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

Base64Result decodeBase64Checked(const std::string& in)
{
    return decodeChecked(in, false);
}

Base64Result decodeBase64StrictChecked(const std::string& in)
{
    return decodeChecked(in, true);
}

std::vector<unsigned char> decodeBase64(const std::string& in)
{
    auto decoded = decodeBase64Checked(in);
    if (!decoded.ok)
        return {};
    return std::move(decoded.data);
}
