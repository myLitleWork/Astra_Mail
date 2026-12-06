#include "EmlParser.h"
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#ifndef _WIN32
#include <cerrno>
#include <iconv.h>
#endif
#include "Utils/Base64.h"


static inline int hexval(unsigned char c)
{
    if ('0' <= c && c <= '9') return c - '0';
    if ('A' <= c && c <= 'F') return c - 'A' + 10;
    if ('a' <= c && c <= 'f') return c - 'a' + 10;
    return -1;
}


static std::string trim(const std::string& s)
{
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

static std::string lowerAscii(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

// Read one logical field, including all of its continuation lines. Never
// search for parameters in unrelated headers or across the header/body boundary.
static std::string getHeaderValue(const std::string& headers,
                                  const std::string& name)
{
    const auto key = lowerAscii(name);
    std::string value;
    bool found = false;
    size_t pos = 0;
    while (pos < headers.size())
    {
        auto end = headers.find('\n', pos);
        if (end == std::string::npos) end = headers.size();
        std::string line = headers.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        if (line.front() == ' ' || line.front() == '\t')
        {
            if (found) value += line; // unfold CRLF, preserve the following whitespace
        }
        else
        {
            if (found) break;
            const auto colon = line.find(':');
            if (colon != std::string::npos && lowerAscii(line.substr(0, colon)) == key)
            {
                found = true;
                value = line.substr(colon + 1);
            }
        }
        pos = end == headers.size() ? end : end + 1;
    }
    return trim(value);
}

using Params = std::map<std::string, std::string>;
static Params parseParams(const std::string& value)
{
    Params params;
    auto pos = value.find(';');
    while (pos != std::string::npos && pos < value.size())
    {
        ++pos;
        while (pos < value.size() && (value[pos] == ' ' || value[pos] == '\t')) ++pos;
        const auto start = pos;
        while (pos < value.size() && value[pos] != '=' && value[pos] != ';') ++pos;
        if (pos == value.size()) break;
        if (value[pos] == ';') continue;
        const auto key = lowerAscii(trim(value.substr(start, pos - start)));
        ++pos;
        while (pos < value.size() && (value[pos] == ' ' || value[pos] == '\t')) ++pos;
        std::string param;
        if (pos < value.size() && value[pos] == '"')
        {
            ++pos;
            bool closed = false;
            while (pos < value.size())
            {
                char c = value[pos++];
                if (c == '"') { closed = true; break; }
                if (c == '\\' && pos < value.size()) c = value[pos++];
                param.push_back(c);
            }
            if (!closed) break;
        }
        else
        {
            const auto startValue = pos;
            while (pos < value.size() && value[pos] != ';') ++pos;
            param = trim(value.substr(startValue, pos - startValue));
        }
        if (!key.empty()) params.emplace(key, param);
        pos = value.find(';', pos);
    }
    return params;
}

static std::string getParam(const Params& params, const std::string& name)
{
    const auto it = params.find(name);
    return it == params.end() ? std::string() : it->second;
}

static bool percentDecode(const std::string& s, std::string& out)
{
    out.clear();
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] != '%') { out.push_back(s[i]); continue; }
        if (i + 2 >= s.size()) return false;
        const int hi = hexval(static_cast<unsigned char>(s[i + 1]));
        const int lo = hexval(static_cast<unsigned char>(s[i + 2]));
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
    }
    return true;
}

static bool supportedNameCharset(const std::string& charset)
{
    const auto name = lowerAscii(charset);
    return name.empty() || name == "utf-8" || name == "us-ascii" || name == "ascii";
}

static bool isAsciiName(const std::string& value)
{
    if (value.empty()) return false;
    for (unsigned char c : value)
        if (c < 32 || c > 126) return false;
    return true;
}

static std::string extendedName(const Params& params, const std::string& name)
{
    std::string joined;
    const auto single = params.find(name + "*");
    bool encoded = single != params.end();
    if (encoded) joined = single->second;
    else
    {
        // Bound by the number of parameters; reject gaps rather than export
        // a truncated name/extension from an incomplete continuation sequence.
        size_t used = 0;
        for (size_t i = 0; i < params.size(); ++i)
        {
            const auto key = name + "*" + std::to_string(i);
            auto it = params.find(key + "*");
            const bool pieceEncoded = it != params.end();
            if (!pieceEncoded) it = params.find(key);
            if (it == params.end()) break;
            ++used;
            if (i == 0) encoded = pieceEncoded;
            // Decode once after joining encoded pieces: a percent escape may
            // straddle the boundary. Escape literal '%' in unencoded pieces.
            if (pieceEncoded) joined += it->second;
            else for (char c : it->second) joined += c == '%' ? "%25" : std::string(1, c);
        }
        size_t pieces = 0;
        const auto prefix = name + "*";
        for (const auto& item : params)
            if (item.first.compare(0, prefix.size(), prefix) == 0) ++pieces;
        if (used == 0 || used != pieces) return {};
    }
    if (encoded)
    {
        const auto first = joined.find('\'');
        const auto second = first == std::string::npos ? first : joined.find('\'', first + 1);
        if (second == std::string::npos) return {};
        const bool knownCharset = supportedNameCharset(joined.substr(0, first));
        joined.erase(0, second + 1); // charset'language'value
        std::string decoded;
        if (!percentDecode(joined, decoded)) return {};
        // ASCII bytes are the same in the mail charsets this program meets.
        // Non-ASCII bytes still require a charset the name decoder knows.
        if (knownCharset || isAsciiName(decoded)) return decoded;
        return {};
    }
    std::string decoded;
    return percentDecode(joined, decoded) ? decoded : std::string();
}

// Some senders use encoded-words in ordinary filename/name parameters.
// Preserve unsupported/malformed words instead of treating undecodable data
// as an empty name or guessing a character set.
static std::string decodeNameWords(const std::string& input)
{
    std::string out;
    size_t pos = 0;
    bool previousWord = false;
    while (pos < input.size())
    {
        const auto start = input.find("=?", pos);
        if (start == std::string::npos) { out += input.substr(pos); break; }
        const auto charsetEnd = input.find('?', start + 2);
        const auto encodingEnd = charsetEnd == std::string::npos ? charsetEnd : input.find('?', charsetEnd + 1);
        const auto end = encodingEnd == std::string::npos ? encodingEnd : input.find("?=", encodingEnd + 1);
        std::string decoded;
        bool valid = end != std::string::npos && supportedNameCharset(input.substr(start + 2, charsetEnd - start - 2));
        if (valid)
        {
            const auto encoding = lowerAscii(input.substr(charsetEnd + 1, encodingEnd - charsetEnd - 1));
            const auto payload = input.substr(encodingEnd + 1, end - encodingEnd - 1);
            if (encoding == "b")
            {
                const auto bytes = decodeBase64StrictChecked(payload);
                valid = !payload.empty() && bytes.ok;
                if (valid)
                    decoded.assign(bytes.data.begin(), bytes.data.end());
            }
            else if (encoding == "q")
            {
                for (size_t i = 0; i < payload.size() && valid; ++i)
                {
                    char c = payload[i];
                    if (c == '_') c = ' ';
                    else if (c == '=')
                    {
                        if (i + 2 >= payload.size()) { valid = false; break; }
                        const int hi = hexval(static_cast<unsigned char>(payload[i + 1]));
                        const int lo = hexval(static_cast<unsigned char>(payload[i + 2]));
                        if (hi < 0 || lo < 0) { valid = false; break; }
                        c = static_cast<char>((hi << 4) | lo);
                        i += 2;
                    }
                    decoded.push_back(c);
                }
            }
            else valid = false;
        }
        if (!valid)
        {
            out += input.substr(pos, start + 2 - pos);
            pos = start + 2;
            previousWord = false;
            continue;
        }
        const auto between = input.substr(pos, start - pos);
        if (!previousWord || !trim(between).empty()) out += between;
        out += decoded;
        previousWord = true;
        pos = end + 2;
    }
    return out;
}

static std::string attachmentName(const Params& params, const std::string& key)
{
    const auto extended = extendedName(params, key);
    return extended.empty() ? decodeNameWords(getParam(params, key)) : extended;
}

ParsedPart EmlParser::parsePart(const MimePart& p)
{
    ParsedPart out;
    out.body = p.body;

    // Content-Type
    std::string ct = getHeaderValue(p.headers, "Content-Type");
    out.contentType = ct;

    const auto typeParams = parseParams(ct);
    out.charset = getParam(typeParams, "charset");
    const auto mediaType = lowerAscii(trim(ct.substr(0, ct.find(';'))));
    out.isTextPlain = mediaType.empty() || mediaType == "text/plain";
    out.isTextHtml = mediaType == "text/html";

    // Content-Transfer-Encoding
    out.transferEncoding =
            lowerAscii(getHeaderValue(p.headers, "Content-Transfer-Encoding"));

    // Content-Disposition
    std::string cd = getHeaderValue(p.headers, "Content-Disposition");
    out.filename = attachmentName(parseParams(cd), "filename");
    if (out.filename.empty()) out.filename = attachmentName(typeParams, "name");
    if (out.filename.empty()) out.filename = attachmentName(typeParams, "filename");
    const auto disposition = lowerAscii(trim(cd.substr(0, cd.find(';'))));
    out.isAttachment = disposition == "attachment" || !out.filename.empty();
    return out;
}


bool EmlParser::splitToPartsImpl(const std::string& raw,
                                std::vector<MimePart>& outParts,
                                std::string& err,
                                unsigned depth)
{
    outParts.clear();
    err.clear();
    if (depth > 32) { err = "MIME nesting limit exceeded"; return false; }
    MimePart part;
    if (!splitHeadersBody(raw, part.headers, part.body))
    {
        err = "missing header/body separator";
        outParts.clear();
        return false;
    }
    const auto type = lowerAscii(getHeaderValue(part.headers, "Content-Type"));
    if (type.compare(0, 10, "multipart/") != 0 || parsePart({part.headers, {}}).isAttachment)
    {
        outParts.push_back(std::move(part));
        return true;
    }
    const auto boundary = extractBoundary(part.headers);
    if (boundary.empty()) { err = "multipart boundary missing"; return false; }
    const auto chunks = splitMultipart(part.body, boundary);
    if (chunks.empty()) { err = "multipart incomplete or no parts found"; return false; }
    for (const auto& chunk : chunks)
    {
        std::vector<MimePart> nested;
        if (!splitToPartsImpl(chunk, nested, err, depth + 1))
        {
            outParts.clear();
            return false;
        }
        for (auto& leaf : nested) outParts.push_back(std::move(leaf));
    }
    return true;
}

bool EmlParser::loadFile(const std::string& path, std::string& out, std::string& err)
{
    err.clear();
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        err = "cannot open eml: " + path;
        return false;
    }

    out.assign(std::istreambuf_iterator<char>(f),
               std::istreambuf_iterator<char>());
    return true;
}

static bool findHeaderSeparator(const std::string& src, size_t& pos, size_t& length)
{
    // A MIME part may have no fields. Its empty header block ends with the
    // first CRLF/LF, rather than the two line breaks after a nonempty field.
    if (src.compare(0, 2, "\r\n") == 0) { pos = 0; length = 2; return true; }
    if (!src.empty() && src.front() == '\n') { pos = 0; length = 1; return true; }
    const auto crlf = src.find("\r\n\r\n");
    const auto lf = src.find("\n\n");
    pos = crlf != std::string::npos && (lf == std::string::npos || crlf < lf) ? crlf : lf;
    if (pos == std::string::npos)
        return false;
    length = pos == crlf ? 4 : 2;
    return true;
}

bool EmlParser::splitHeadersBody(const std::string& src,
                                 std::string& headers,
                                 std::string& body)
{
    headers.clear();
    body.clear();
    size_t pos, length;
    if (!findHeaderSeparator(src, pos, length))
        return false;

    headers = src.substr(0, pos);
    body = src.substr(pos + length);
    return true;
}

std::string EmlParser::extractBoundary(const std::string& headers)
{
    return getParam(parseParams(getHeaderValue(headers, "Content-Type")), "boundary");
}

std::vector<std::string> EmlParser::splitMultipart(const std::string& body,
                                                   const std::string& boundary)
{
    std::vector<std::string> chunks;

    const std::string sep = "--" + boundary;
    size_t pos = 0;
    size_t contentStart = 0;
    bool opened = false;
    while (pos < body.size())
    {
        auto end = body.find('\n', pos);
        if (end == std::string::npos) end = body.size();
        auto lineEnd = end;
        if (lineEnd > pos && body[lineEnd - 1] == '\r') --lineEnd;
        const auto line = body.substr(pos, lineEnd - pos);
        if (line.compare(0, sep.size(), sep) == 0)
        {
            auto suffix = line.substr(sep.size());
            const bool closing = suffix.compare(0, 2, "--") == 0;
            if (closing) suffix.erase(0, 2);
            if (suffix.find_first_not_of(" \t") == std::string::npos)
            {
                if (opened)
                {
                    // Only the line break introducing the boundary belongs
                    // to the delimiter. Earlier line breaks are payload bytes.
                    auto contentEnd = pos;
                    if (contentEnd > contentStart && body[contentEnd - 1] == '\n') {
                        --contentEnd;
                        if (contentEnd > contentStart && body[contentEnd - 1] == '\r') --contentEnd;
                    }
                    chunks.push_back(body.substr(contentStart, contentEnd - contentStart));
                }
                if (closing) return chunks;
                opened = true;
                contentStart = end < body.size() ? end + 1 : end;
            }
        }
        pos = end < body.size() ? end + 1 : end;
    }
    // Do not export/mark a message on the strength of a partially parsed body.
    return {};
}

bool EmlParser::splitToParts(const std::string& emlPath,
                             std::vector<MimePart>& outParts,
                             std::string& err)
{
    std::string raw;
    if (!loadFile(emlPath, raw, err))
        return false;

    return splitToPartsImpl(raw, outParts, err);
}


bool EmlParser::extractTopHeaders(const std::string& rawEml,
                                  std::string& headers,
                                  std::string& body)
{
    return splitHeadersBody(rawEml, headers, body);
}

bool EmlParser::readHeaderBlock(const std::string& rawEml, std::string& headers)
{
    headers.clear();
    size_t pos, length;
    if (!findHeaderSeparator(rawEml, pos, length))
        return false;
    headers.assign(rawEml.data(), pos);
    return true;
}

std::string EmlParser::extractSubject(const std::string& headers)
{
    auto v = getHeaderValue(headers, "Subject");
    if (v.empty())
        return "NO_SUBJECT";

    return v;
}

static bool validUtf8(const std::string& bytes)
{
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data());
    const auto* end = p + bytes.size();
    while (p < end)
    {
        if (*p < 0x80) { ++p; continue; }
        if (*p < 0xC2) return false;
        int need = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : 1;
        if (p + need >= end) return false;
        if (*p == 0xE0 && p[1] < 0xA0) return false;
        if (*p == 0xED && p[1] >= 0xA0) return false;
        if (*p == 0xF0 && p[1] < 0x90) return false;
        if (*p == 0xF4 && p[1] >= 0x90) return false;
        if (*p >= 0xF5) return false;
        ++p;
        for (int i = 0; i < need; ++i, ++p)
            if ((*p & 0xC0) != 0x80) return false;
    }
    return true;
}

static void appendUtf8(std::string& out, uint32_t code)
{
    if (code < 0x80) out.push_back(static_cast<char>(code));
    else if (code < 0x800)
    {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

static bool headerCharset(const std::string& charset, std::string& kind)
{
    kind = lowerAscii(charset);
    if (kind == "utf-8" || kind == "us-ascii" || kind == "ascii") return true;
    if (kind == "windows-1251" || kind == "cp1251" || kind == "windows1251") return true;
    return false;
}

static bool convertHeaderBytes(const std::string& kind, const std::string& bytes, std::string& out)
{
    out.clear();
    if (kind == "utf-8")
    {
        if (!validUtf8(bytes)) return false;
        out = bytes;
        return true;
    }
    if (kind == "us-ascii" || kind == "ascii")
    {
        for (unsigned char c : bytes)
            if (c > 127) return false;
        out = bytes;
        return true;
    }
    // windows-1251 / cp1251. 0x98 is undefined and fails the field.
    static const uint16_t cp1251[128] = {
        0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,
        0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
        0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,
        0x0000,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
        0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,
        0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
        0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,
        0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457
    };
    for (unsigned char c : bytes)
    {
        if (c < 0x80) { out.push_back(static_cast<char>(c)); continue; }
        uint16_t code = c < 0xC0 ? cp1251[c - 0x80] : static_cast<uint16_t>(0x0410 + (c - 0xC0));
        if (code == 0) return false;
        appendUtf8(out, code);
    }
    return true;
}

std::string EmlParser::rawHeaderField(const std::string& headers, const std::string& name)
{
    return getHeaderValue(headers, name);
}

bool EmlParser::decodeTextCharset(const std::string& charset, const std::string& bytes, std::string& utf8)
{
    std::string kind;
    if (headerCharset(charset.empty() ? "utf-8" : charset, kind))
        return convertHeaderBytes(kind, bytes, utf8);
#ifndef _WIN32
    // Disallow iconv modifiers supplied by the message, including //IGNORE.
    if (charset.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:") != std::string::npos)
        return false;
    struct Converter
    {
        iconv_t handle;
        ~Converter() { if (handle != (iconv_t)-1) iconv_close(handle); }
    } converter{iconv_open("UTF-8", charset.c_str())};
    if (converter.handle == (iconv_t)-1)
        return false;

    char* input = const_cast<char*>(bytes.data());
    size_t remaining = bytes.size();
    utf8.clear();
    while (remaining)
    {
        char buffer[4096];
        char* output = buffer;
        size_t free = sizeof(buffer);
        const auto result = iconv(converter.handle, &input, &remaining, &output, &free);
        if (result == static_cast<size_t>(-1) && errno != E2BIG)
            return false;
        utf8.append(buffer, output);
    }
    return true;
#else
    return false;
#endif
}

static bool decodeHeaderWord(const std::string& charset, const std::string& encoding, const std::string& payload, std::string& decoded)
{
    std::string kind;
    if (!headerCharset(charset, kind)) return false;
    std::string bytes;
    if (encoding == "b")
    {
        const auto result = decodeBase64StrictChecked(payload);
        if (payload.empty() || !result.ok) return false;
        bytes.assign(result.data.begin(), result.data.end());
    }
    else if (encoding == "q")
    {
        for (size_t i = 0; i < payload.size(); ++i)
        {
            unsigned char c = static_cast<unsigned char>(payload[i]);
            if (c == '_') c = ' ';
            else if (c == '=')
            {
                if (i + 2 >= payload.size()) return false;
                const int hi = hexval(static_cast<unsigned char>(payload[i + 1]));
                const int lo = hexval(static_cast<unsigned char>(payload[i + 2]));
                if (hi < 0 || lo < 0) return false;
                c = static_cast<unsigned char>((hi << 4) | lo);
                i += 2;
            }
            else if (c == '\r' || c == '\n')
                return false;
            bytes.push_back(static_cast<char>(c));
        }
    }
    else return false;
    return convertHeaderBytes(kind, bytes, decoded);
}

EmlParser::DecodedHeaderField EmlParser::decodeHeaderField(const std::string& headers, const std::string& name)
{
    DecodedHeaderField result;
    const std::string input = getHeaderValue(headers, name);
    std::string text;
    size_t pos = 0;
    bool previousWord = false;
    while (pos < input.size())
    {
        const auto start = input.find("=?", pos);
        if (start == std::string::npos)
        {
            text += input.substr(pos);
            break;
        }
        const auto charsetEnd = input.find('?', start + 2);
        const auto encodingEnd = charsetEnd == std::string::npos ? charsetEnd : input.find('?', charsetEnd + 1);
        const auto end = encodingEnd == std::string::npos ? encodingEnd : input.find("?=", encodingEnd + 1);
        if (charsetEnd == std::string::npos || encodingEnd == std::string::npos || end == std::string::npos)
        {
            text += input.substr(pos);
            break;
        }
        std::string decoded;
        const bool wordOk = decodeHeaderWord(
                input.substr(start + 2, charsetEnd - start - 2),
                lowerAscii(input.substr(charsetEnd + 1, encodingEnd - charsetEnd - 1)),
                input.substr(encodingEnd + 1, end - encodingEnd - 1),
                decoded);
        if (!wordOk)
            return {};
        const auto between = input.substr(pos, start - pos);
        if (!previousWord || !trim(between).empty()) text += between;
        text += decoded;
        previousWord = true;
        pos = end + 2;
    }
    result.ok = true;
    result.text = std::move(text);
    return result;
}

bool EmlParser::splitToPartsFromRaw(const std::string& rawEml,
                                    std::vector<MimePart>& outParts,
                                    std::string& err)
{
    return splitToPartsImpl(rawEml, outParts, err);
}

