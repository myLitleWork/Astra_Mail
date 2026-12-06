#include "IncomingMessageText.h"

#include <iomanip>
#include <locale>
#include <map>
#include <regex>
#include <sstream>

namespace astra_mail
{
namespace
{
    std::string lowerAscii(std::string text)
    {
        for (char& ch : text)
            if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        return text;
    }

    std::string trim(const std::string& text)
    {
        const auto start = text.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return {};
        return text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
    }

    std::string oneLine(std::string text)
    {
        for (char& ch : text)
            if (static_cast<unsigned char>(ch) < 32 || ch == 127) ch = ' ';
        return trim(text);
    }

    std::string headerText(const std::string& headers, const std::string& name)
    {
        const auto decoded = EmlParser::decodeHeaderField(headers, name);
        return oneLine(decoded.ok ? decoded.text : EmlParser::rawHeaderField(headers, name));
    }

    std::string senderMailbox(const std::string& from)
    {
        bool quoted = false;
        unsigned comments = 0;
        std::string address;
        for (size_t i = 0; i < from.size(); ++i)
        {
            const char ch = from[i];
            if ((quoted || comments) && ch == '\\' && i + 1 < from.size())
            {
                if (quoted) address += from.substr(i, 2);
                ++i;
                continue;
            }
            if (!quoted && ch == '(') { ++comments; continue; }
            if (comments)
            {
                if (ch == ')') --comments;
                continue;
            }
            if (ch == '"') quoted = !quoted;
            if (!quoted && ch == '<') { address.clear(); continue; }
            if (!quoted && (ch == '>' || ch == ',')) break;
            address += ch;
        }
        address = trim(address);
        return address.find('@') == std::string::npos ? std::string() : address;
    }

    std::string senderFilename(const std::string& mailbox, const std::unordered_map<std::string, Contact>& contacts)
    {
        const auto address = lowerAscii(mailbox);
        std::string name;
        for (const auto& entry : contacts)
        {
            const Contact& contact = entry.second;
            if (lowerAscii(trim(contact.email)) == address && !contact.nickName.empty() &&
                (name.empty() || contact.nickName < name))
                name = contact.nickName;
        }
        name = trim(name.empty() ? mailbox : name);
        if (name.empty()) name = "неизвестный-отправитель";
        for (char& ch : name)
            if (static_cast<unsigned char>(ch) < 32 || ch == 127 || std::string("/\\:*?\"<>|").find(ch) != std::string::npos)
                ch = '_';
        // Leave room for the timestamp, extension and suffixes on FAT/NTFS/Unix.
        if (name.size() > 200)
        {
            size_t end = 200;
            while ((static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;
            name.resize(end);
        }
        return name;
    }

    std::string dateFilename(const std::string& date)
    {
        // Keep the sender's wall-clock time. The Date header in the report retains the zone.
        static const std::regex pattern(
            R"(^(?:[A-Za-z]{3},[ \t]*)?([0-9]{1,2})[ \t]+([A-Za-z]{3})[ \t]+([0-9]{2,4})[ \t]+([0-9]{2}):([0-9]{2})(?::([0-9]{2}))?(?:[ \t]|$))");
        static const std::map<std::string, int> months{
            {"jan", 1}, {"feb", 2}, {"mar", 3}, {"apr", 4}, {"may", 5}, {"jun", 6},
            {"jul", 7}, {"aug", 8}, {"sep", 9}, {"oct", 10}, {"nov", 11}, {"dec", 12}
        };
        const auto prefix = date.substr(0, 100);
        std::smatch fields;
        if (!std::regex_search(prefix, fields, pattern)) return "без-даты";
        const auto month = months.find(lowerAscii(fields[2]));
        if (month == months.end()) return "без-даты";
        const int day = std::stoi(fields[1]);
        int year = std::stoi(fields[3]);
        if (fields[3].length() == 2) year += year < 50 ? 2000 : 1900;
        if (fields[3].length() == 3) year += 1900;
        const int hour = std::stoi(fields[4]);
        const int minute = std::stoi(fields[5]);
        const int second = fields[6].matched ? std::stoi(fields[6]) : 0;
        const int days[] = {31, 28 + (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)),
                            31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        if (year < 1900 || day < 1 || day > days[month->second - 1] || hour > 23 || minute > 59 || second > 60)
            return "без-даты";

        std::ostringstream name;
        name.imbue(std::locale::classic());
        name << year << std::setfill('0') << '-' << std::setw(2) << month->second
             << '-' << std::setw(2) << day << '_' << std::setw(2) << hour
             << '-' << std::setw(2) << minute << '-' << std::setw(2) << second;
        return name.str();
    }

    std::string htmlEntity(const std::string& entity)
    {
        static const std::map<std::string, std::string> named{
            {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"},
            {"nbsp", " "}, {"ensp", " "}, {"emsp", " "}, {"thinsp", " "},
            {"ndash", "–"}, {"mdash", "—"}, {"hellip", "…"}, {"laquo", "«"}, {"raquo", "»"},
            {"lsquo", "‘"}, {"rsquo", "’"}, {"ldquo", "“"}, {"rdquo", "”"},
            {"copy", "©"}, {"reg", "®"}, {"trade", "™"}, {"bull", "•"}
        };
        if (entity.empty() || entity.front() != '#')
        {
            const auto it = named.find(entity);
            return it == named.end() ? std::string() : it->second;
        }
        const bool hex = entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X');
        const auto digits = entity.substr(hex ? 2 : 1);
        if (digits.empty() || digits.size() > (hex ? 6u : 7u) ||
            digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") != std::string::npos)
            return {};
        auto code = std::stoul(digits, nullptr, hex ? 16 : 10);
        if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return {};
        if (code < 128) return std::string(1, static_cast<char>(code));
        std::string utf8;
        const size_t count = code < 0x800 ? 2 : (code < 0x10000 ? 3 : 4);
        utf8.resize(count);
        for (size_t i = count - 1; i > 0; --i)
        {
            utf8[i] = static_cast<char>(0x80 | (code & 0x3F));
            code >>= 6;
        }
        utf8.front() = static_cast<char>((count == 2 ? 0xC0 : count == 3 ? 0xE0 : 0xF0) | code);
        return utf8;
    }

    std::string htmlToText(const std::string& html)
    {
        static const std::string spaces = " \t\r\n\f\v";
        std::string text;
        std::string lowerHtml;
        bool space = false;
        bool pre = false;
        for (size_t i = 0; i < html.size();)
        {
            if (html.compare(i, 4, "<!--") == 0)
            {
                const auto end = html.find("-->", i + 4);
                if (end == std::string::npos) break;
                i = end + 3;
                continue;
            }
            if (html[i] == '<' && i + 1 < html.size() &&
                std::string("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ/!").find(html[i + 1]) != std::string::npos)
            {
                size_t end = i + 1;
                for (char quote = 0; end < html.size(); ++end)
                {
                    if (quote) { if (html[end] == quote) quote = 0; }
                    else if (html[end] == '>') break;
                    else if (html[end] == '"' || html[end] == '\'') quote = html[end];
                }
                if (end == html.size()) break;
                auto tag = lowerAscii(html.substr(i + 1, end - i - 1));
                const bool closing = !tag.empty() && tag.front() == '/';
                if (closing) tag.erase(0, 1);
                tag = tag.substr(0, tag.find_first_of(" \t\r\n/"));
                i = end + 1;
                if (!closing && (tag == "head" || tag == "script" || tag == "style"))
                {
                    if (lowerHtml.empty()) lowerHtml = lowerAscii(html);
                    const auto close = lowerHtml.find("</" + tag, i);
                    if (close == std::string::npos) break;
                    i = close;
                    continue;
                }
                if (tag == "pre") pre = !closing;
                if (tag == "br" || tag == "p" || tag == "div" || tag == "li" || tag == "tr" ||
                    tag == "blockquote" || tag == "pre" ||
                    (tag.size() == 2 && tag.front() == 'h' && tag.back() >= '1' && tag.back() <= '6'))
                {
                    if (!text.empty() && (text.back() != '\n' || tag == "br")) text += '\n';
                    space = false;
                }
                if (closing && (tag == "td" || tag == "th")) space = true;
                continue;
            }
            const char ch = html[i++];
            std::string value(1, ch);
            if (ch == '&')
            {
                const auto length = html.substr(i, 16).find(';');
                if (length != std::string::npos)
                {
                    auto decoded = htmlEntity(html.substr(i, length));
                    if (!decoded.empty()) { value = std::move(decoded); i += length + 1; }
                }
            }
            if (!pre && value.size() == 1 && spaces.find(value.front()) != std::string::npos)
            {
                space = true;
                continue;
            }
            if (space && !text.empty() && text.back() != '\n') text += ' ';
            space = false;
            text += value;
        }
        return trim(text);
    }
}

bool hasIncomingText(const std::string& text)
{
    for (size_t i = 0; i < text.size();)
    {
        const unsigned char ch = text[i];
        if (ch <= 32 || ch == 127) ++i;
        else if (text.compare(i, 2, "\u00a0") == 0 || text.compare(i, 2, "\u0085") == 0) i += 2;
        else if (text.compare(i, 3, "\ufeff") == 0 || text.compare(i, 3, "\u3000") == 0 ||
                 text.compare(i, 3, "\u1680") == 0 || text.compare(i, 3, "\u205f") == 0 ||
                 text.compare(i, 3, "\u2028") == 0 || text.compare(i, 3, "\u2029") == 0 ||
                 text.compare(i, 3, "\u202f") == 0) i += 3;
        else if (text.compare(i, 2, "\xe2\x80") == 0 && i + 2 < text.size() &&
                 static_cast<unsigned char>(text[i + 2]) >= 0x80 &&
                 static_cast<unsigned char>(text[i + 2]) <= 0x8B) i += 3;
        else return true;
    }
    return false;
}

bool decodeIncomingText(const ParsedPart& part, const std::vector<uint8_t>& bytes, std::string& text)
{
    if (!EmlParser::decodeTextCharset(part.charset, std::string(bytes.begin(), bytes.end()), text))
        return false;
    if (part.isTextHtml) text = htmlToText(text);
    return true;
}

ExportedAttachment makeIncomingMessageText(
        const std::string& headers,
        const std::unordered_map<std::string, Contact>& contacts,
        const std::vector<IncomingAttachmentInfo>& attachments,
        const std::string& body)
{
    const auto from = headerText(headers, "From");
    const auto sender = senderMailbox(EmlParser::rawHeaderField(headers, "From"));
    const auto date = headerText(headers, "Date");
    const auto cc = headerText(headers, "Cc");
    const auto bcc = headerText(headers, "Bcc");
    const auto messageId = headerText(headers, "Message-ID");
    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << "От кого: " << (from.empty() ? "не указано" : from) << '\n'
           << "Кому: " << headerText(headers, "To") << '\n';
    if (!cc.empty()) report << "Копия: " << cc << '\n';
    if (!bcc.empty()) report << "Скрытая копия: " << bcc << '\n';
    report << "Тема: " << headerText(headers, "Subject") << '\n'
           << "Дата и время отправки: " << (date.empty() ? "не указаны" : date) << '\n';
    if (!messageId.empty()) report << "ID письма: " << messageId << '\n';
    report << (attachments.empty() ? "Вложения: нет" : "Вложения:") << '\n';
    for (const auto& attachment : attachments)
    {
        const auto filename = oneLine(attachment.filename);
        report << "- " << (filename.empty() ? "attachment.bin" : filename)
               << " (" << attachment.bytes << " байт)\n";
    }
    report << "\nТекст сообщения\n\n" << body;
    if (!body.empty() && body.back() != '\n') report << '\n';
    const auto contents = report.str();
    return {senderFilename(sender, contacts) + "_" + dateFilename(date) + ".txt",
            {contents.begin(), contents.end()}, true};
}
}
