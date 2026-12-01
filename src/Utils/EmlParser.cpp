#include "EmlParser.h"
#include <fstream>
#include <iostream>
#include <map>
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
        if (second == std::string::npos || !supportedNameCharset(joined.substr(0, first))) return {};
        joined.erase(0, second + 1); // charset'language'value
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
                valid = !payload.empty() && payload.size() % 4 == 0 &&
                    payload.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") == std::string::npos;
                const auto padding = payload.find('=');
                if (padding != std::string::npos)
                    valid = valid && padding >= payload.size() - 2 && payload.find_first_not_of('=', padding) == std::string::npos;
                if (valid)
                {
                    const auto bytes = decodeBase64(payload);
                    decoded.assign(bytes.begin(), bytes.end());
                }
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
    out.isTextPlain = lowerAscii(trim(ct.substr(0, ct.find(';')))) == "text/plain";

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
    splitHeadersBody(raw, part.headers, part.body);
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

void EmlParser::splitHeadersBody(const std::string& src,
                                 std::string& headers,
                                 std::string& body)
{
    headers.clear();
    body.clear();

    const auto crlf = src.find("\r\n\r\n");
    const auto lf = src.find("\n\n");
    const auto pos = crlf != std::string::npos && (lf == std::string::npos || crlf < lf) ? crlf : lf;
    if (pos != std::string::npos)
    {
        headers = src.substr(0, pos);
        body = src.substr(pos + (pos == crlf ? 4 : 2));
        return;
    }

    // совсем странно — считаем всё body
    body = src;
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
    splitHeadersBody(rawEml, headers, body);
    return rawEml.find("\r\n\r\n") != std::string::npos || rawEml.find("\n\n") != std::string::npos;
}

std::string EmlParser::extractSubject(const std::string& headers)
{
    auto v = getHeaderValue(headers, "Subject");
    if (v.empty())
        return "NO_SUBJECT";

    return v;
}

bool EmlParser::splitToPartsFromRaw(const std::string& rawEml,
                                    std::vector<MimePart>& outParts,
                                    std::string& err)
{
    return splitToPartsImpl(rawEml, outParts, err);
}

