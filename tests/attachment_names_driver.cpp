#include "Utils/Base64.h"
#include "Utils/EmlParser.h"
#include "menu/AttachmentExporter.h"
#include "Resolver/Resolvers/SubjectFolderResolver.h"
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace astra_mail;
static int checks = 0;
static void check(bool ok, const char* label)
{
    if (!ok) throw std::runtime_error(label);
    ++checks;
    std::cout << "PASS " << label << '\n';
}
static ParsedPart parse(const std::string& value)
{
    return EmlParser::parsePart({value, "synthetic bytes"});
}
static std::string read(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

static int checkBase64Memory()
{
    // Run in a separate process: the Linux runner applies RLIMIT_AS=200 MiB.
    // Keep only the real 64 MiB input and its 48 MiB output alive at once.
    const std::string input(64u * 1024u * 1024u, 'Q');
    const auto decoded = decodeBase64Checked(input);
    check(decoded.ok, "large valid base64 decodes");
    check(decoded.data.size() == 48u * 1024u * 1024u, "large base64 has its exact decoded length");
    const unsigned char expected[] = {0x41, 0x04, 0x10};
    bool intact = true;
    for (size_t i = 0; i < decoded.data.size(); ++i)
        if (decoded.data[i] != expected[i % 3]) { intact = false; break; }
    check(intact, "large base64 preserves every decoded byte");
    std::cout << "BASE64_MEMORY_CHECKS=" << checks << '/' << checks << '\n';
    return 0;
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try {
        if (std::string(argv[1]) == "--base64-memory") return checkBase64Memory();
        const fs::path root(argv[1]);
        fs::create_directories(root);
        const std::string prefix = "Content-Type: application/octet-stream\r\n";
        for (const auto& disposition : {
            "Content-Disposition: attachment; filename=\"2009.ATL\"",
            "Content-Disposition: attachment;\r\n filename=\"2009.ATL\"",
            "Content-Disposition: attachment;\n\tfilename=\"2009.ATL\"",
            "content-disposition: ATTACHMENT;\r\n\tFILENAME = \"2009.ATL\"",
            "Content-Disposition: attachment;\r\n size=1;\r\n filename=2009.ATL   "}) {
            const auto part = parse(prefix + disposition);
            check(part.isAttachment && part.filename == "2009.ATL", "ordinary and folded filename survives sender formatting");
        }
        check(parse(prefix + "X-Content-Disposition: attachment; filename=bad\r\nContent-Disposition: attachment; filename=2009.ATL").filename == "2009.ATL", "header name matches a complete field");
        check(parse(prefix + "Content-Disposition: attachment;\r\nX-Other: filename=bad").filename.empty(), "filename is not borrowed from another header");
        check(parse(prefix + "Content-Disposition: attachment; xfilename=bad; filename=2009.ATL").filename == "2009.ATL", "parameter name matches a complete token");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"a;b.ATL\"").filename == "a;b.ATL", "semicolon inside quoted filename is retained");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"a\\\"b.ATL\"").filename == "a\"b.ATL", "quoted pair in filename is decoded");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"broken\r\nX-Other: filename=bad").filename.empty(), "unterminated quoted name does not consume another field");
        for (const auto& disposition : {
            "Content-Disposition: attachment; filename*=UTF-8''2009.ATL",
            "Content-Disposition: attachment; filename*=\"UTF-8''2009.ATL\"",
            "Content-Disposition: attachment; filename*=UTF-8'en'2009.ATL",
            "Content-Disposition: attachment; filename=wrong.txt; filename*=UTF-8''2009.ATL",
            "Content-Disposition: attachment;\r\n filename*1*=09.ATL;\r\n filename*0*=UTF-8''20",
            "Content-Disposition: attachment; filename*0=20; filename*1=09.ATL",
            "Content-Disposition: attachment; filename*0*=UTF-8''20; filename*1=09.ATL"})
            check(parse(prefix + disposition).filename == "2009.ATL", "extended filename, quotes and ordered continuations are decoded");
        check(parse(prefix + "Content-Disposition: attachment; filename*=UTF-8''a+b%20c.ATL").filename == "a+b c.ATL", "percent decoding preserves literal plus");
        check(parse(prefix + "Content-Disposition: attachment; filename*=UTF-8''%D0%A2%D0%B5%D1%81%D1%82.ATL").filename == u8"Тест.ATL", "UTF-8 extended name keeps its original bytes");
        for (const auto& suffix : {
            "filename*=UTF-8''bad%ZZ.ATL",
            "filename*0*=UTF-8''20; filename*2*=09.ATL"})
            check(parse(prefix + "Content-Disposition: attachment; filename=2009.ATL; " + suffix).filename == "2009.ATL", "invalid extended value falls back to intact plain filename");
        check(parse(prefix + "Content-Disposition: attachment; filename*=windows-1251''2009.ATL").filename == "2009.ATL", "ASCII filename is kept when the charset label is windows-1251");
        check(parse(prefix + "Content-Disposition: attachment; filename*=koi8-r''2009.ATL").filename == "2009.ATL", "ASCII filename is kept for any charset label");
        check(parse(prefix + "Content-Disposition: attachment; filename*=unknown''bad.ATL").filename == "bad.ATL", "ASCII extended name is accepted instead of being discarded");
        check(parse(prefix + "Content-Disposition: attachment; filename=2009.ATL; filename*=windows-1251''%D2%E5.ATL").filename == "2009.ATL", "non-ASCII bytes in an unsupported name charset fall back to the plain filename");
        check(parse(prefix + "Content-Disposition: attachment; filename*=windows-1251''%D2%E5.ATL").filename.empty(), "non-ASCII unsupported name does not invent a decoded filename");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"=?UTF-8?B?MjAwOS5BVEw=?=\"").filename == "2009.ATL", "base64 encoded-word filename is decoded");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"=?UTF-8?Q?2009=2EATL?=\"").filename == "2009.ATL", "Q encoded-word filename is decoded");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"=?UTF-8?Q?20?=\r\n =?UTF-8?Q?09.ATL?=\"").filename == "2009.ATL", "folded adjacent encoded words join without added space");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"=?unknown?Q?2009.ATL?=\"").filename == "=?unknown?Q?2009.ATL?=", "unsupported encoded-word charset is preserved without guessing");
        check(parse(prefix + "Content-Disposition: attachment; filename=\"=?UTF-8?B?====?=\"").filename == "=?UTF-8?B?====?=", "malformed base64 name is retained instead of decoded to empty");
        check(parse("Content-Type: application/octet-stream;\r\n NAME=\"2009.ATL\"\r\nContent-Disposition: attachment").filename == "2009.ATL", "Content-Type name supplies missing disposition filename");
        check(parse("Content-Type: application/octet-stream; filename*=UTF-8''2009.ATL\r\nContent-Disposition: attachment").filename == "2009.ATL", "previously supported Content-Type filename fallback is retained");
        check(parse(prefix + "Content-Disposition: inline; filename=2009.ATL").isAttachment, "named inline part remains exportable");
        check(!parse("Content-Type: text/plain; charset=UTF-8").isAttachment, "ordinary text is not an attachment");
        check(parse(prefix + "Content-Disposition: attachment; filename=2009.ATL\r\nContent-Transfer-Encoding: BASE64  ").transferEncoding == "base64", "transfer encoding token ignores case and surrounding whitespace");
        std::vector<MimePart> parts;
        std::string error;
        const std::string eml = "Content-Type: multipart/mixed;\r\n boundary=synthetic\r\n\r\n--synthetic\r\n" + prefix +
            "Content-Disposition: attachment;\r\n filename=\"2009.ATL\"\r\n\r\nX\r\n--synthetic--\r\n";
        check(EmlParser::splitToPartsFromRaw(eml, parts, error) && parts.size() == 1, "raw multipart with folded boundary is split");
        const auto folded = EmlParser::parsePart(parts.front());
        check(folded.filename == "2009.ATL" && folded.body == "X", "raw message preserves attachment name and bytes");
        for (const std::string newline : {"\r\n", "\n"}) {
            const std::string headerlessPayload = "ordinary text" + newline + "--empty-suffix" + newline + newline + "tail";
            const std::string headerless = "Content-Type: multipart/mixed; boundary=empty" + newline + newline +
                "--empty" + newline + newline + headerlessPayload + newline + "--empty" + newline +
                "Content-Disposition: attachment; filename=2009.ATL" + newline + newline + "X" + newline + "--empty--" + newline;
            check(EmlParser::splitToPartsFromRaw(headerless, parts, error) && parts.size() == 2,
                "CRLF and LF mixed messages accept a part with no own header fields");
            check(parts.front().headers.empty() && parts.front().body == headerlessPayload &&
                !EmlParser::parsePart(parts.front()).isAttachment && EmlParser::parsePart(parts.back()).filename == "2009.ATL" && parts.back().body == "X",
                "headerless text and its false boundary do not hide the following attachment");
            const std::string emptyBlock = newline + "body" + newline + newline + "more body";
            std::string headers = "stale", body = "stale";
            check(EmlParser::extractTopHeaders(emptyBlock, headers, body) && headers.empty() && body == emptyBlock.substr(newline.size()),
                "header extraction recognizes an initial empty field block before later body separators");
            headers = "stale";
            check(EmlParser::readHeaderBlock(emptyBlock, headers) && headers.empty(),
                "header-only extraction agrees about an empty header block");
            check(EmlParser::splitToPartsFromRaw(newline, parts, error) && parts.size() == 1 && parts.front().headers.empty() && parts.front().body.empty(),
                "an explicitly empty header block and empty body form a valid leaf");
            const std::string damagedPart = "Content-Type: multipart/mixed; boundary=bad" + newline + newline +
                "--bad" + newline + "Content-Type: text/plain" + newline + "body without separator" + newline + "--bad--" + newline;
            check(!EmlParser::splitToPartsFromRaw(damagedPart, parts, error) && parts.empty() && !error.empty(),
                "a nonempty MIME header block without its separator is still rejected");
            headers = body = "stale";
            const std::string damagedBlock = "Content-Type: text/plain" + newline + "body without separator";
            check(!EmlParser::extractTopHeaders(damagedBlock, headers, body) && headers.empty() && body.empty(),
                "full header extraction rejects a missing separator and clears stale outputs");
            headers = "stale";
            check(!EmlParser::readHeaderBlock(damagedBlock, headers) && headers.empty(),
                "header-only extraction still rejects nonempty blocks without a separator");
        }
        const std::string mixedPayload = "A\r\n\r\nB\n\n";
        const std::string mixed = "Content-Type: application/octet-stream\nContent-Disposition: attachment;\n filename=2009.ATL\n\n" + mixedPayload;
        check(EmlParser::splitToPartsFromRaw(mixed, parts, error) && parts.size() == 1 && parts.front().body == mixedPayload, "LF headers do not consume later CRLF sequences in binary payload");
        std::string mixedHeaders, mixedBody;
        check(EmlParser::extractTopHeaders(mixed, mixedHeaders, mixedBody) && mixedBody == mixedPayload, "top-header extraction uses the first header/body separator");
        const std::string nested = "Content-Type: multipart/mixed; boundary=outer\r\n\r\npreamble\r\n--outer\r\n" + eml + "\r\n--outer--\r\nepilogue";
        check(EmlParser::splitToPartsFromRaw(nested, parts, error) && parts.size() == 1 && EmlParser::parsePart(parts.front()).filename == "2009.ATL", "nested MIME containers expose actual attachment parts");
        const std::string payload = "X--synthetic\r\n--synthetic-suffix\r\nY\r\n\r\n";
        const std::string exact = "Content-Type: multipart/mixed; boundary=synthetic\r\n\r\n--synthetic\r\n" + prefix +
            "Content-Disposition: attachment; filename=2009.ATL\r\n\r\n" + payload + "\r\n--synthetic--\r\n";
        check(EmlParser::splitToPartsFromRaw(exact, parts, error) && parts.size() == 1 && parts.front().body == payload, "boundary-like body text and trailing payload newlines are preserved byte for byte");
        check(!EmlParser::splitToPartsFromRaw(exact.substr(0, exact.find("\r\n--synthetic--")), parts, error) && parts.empty() && !error.empty(), "truncated multipart fails without exposing partial attachments");
        check(!EmlParser::splitToPartsFromRaw("Content-Type: multipart/mixed\r\n\r\ninvalid", parts, error), "missing multipart boundary reports a parse error");
        std::string tooDeep = prefix + "Content-Disposition: attachment; filename=2009.ATL\r\n\r\nX";
        for (int i = 0; i < 34; ++i) {
            const auto boundary = "depth" + std::to_string(i);
            tooDeep = "Content-Type: multipart/mixed; boundary=" + boundary + "\r\n\r\n--" + boundary + "\r\n" + tooDeep + "\r\n--" + boundary + "--\r\n";
        }
        check(!EmlParser::splitToPartsFromRaw(tooDeep, parts, error) && parts.empty(), "excessive MIME nesting fails cleanly with no partial result");
        check(!EmlParser::splitToPartsFromRaw("Subject: Folder Two\r\nContent-Type: text/plain\r\nNo-separator", parts, error) && parts.empty() && !error.empty(), "missing header separator is a parse error with no parts");
        const std::string intact = "Subject: Folder Two\r\nContent-Type: text/plain\r\n\r\nhello";
        check(EmlParser::splitToPartsFromRaw(intact, parts, error) && parts.size() == 1 && !EmlParser::parsePart(parts.front()).isAttachment, "a complete message without attachments still parses");
        const auto damaged = decodeBase64Checked("QUJD=REVG");
        check(!damaged.ok && damaged.data.empty(), "truncated base64 does not yield a partial file");
        const auto blank = decodeBase64Checked("\r\n");
        check(blank.ok && blank.data.empty(), "whitespace-only base64 is a successful empty value");
        const auto padded = decodeBase64Checked("QUJDRA==");
        check(padded.ok && padded.data.size() == 4 && padded.data[0] == 'A' && padded.data[3] == 'D', "well-formed padded base64 still decodes");
        const struct { const char* encoded; const char* expected; } completeBase64[] = {
            {"", ""}, {"QQ==", "A"}, {"QUI=", "AB"}, {"QUJD", "ABC"},
            {"QUJDRA==", "ABCD"}, {"QUJDREU=", "ABCDE"}, {"QUJDREVG", "ABCDEF"}};
        for (const auto& value : completeBase64) {
            const auto mime = decodeBase64Checked(value.encoded);
            const auto strict = decodeBase64StrictChecked(value.encoded);
            check(mime.ok && strict.ok && mime.data == strict.data && std::string(mime.data.begin(), mime.data.end()) == value.expected,
                "complete padded and unpadded quartets have the expected bytes in both base64 modes");
        }
        for (const auto& value : {"=", "==", "====", "Q", "QU", "QUJ", "QUJDQ", "Q===", "QQ=", "QQ===", "QUI==", "QUJD=", "QUJD=REVG", "QQ==QQ==", "QUI=A", "Q=Q=", "QQ==\r\nA"}) {
            const auto mime = decodeBase64Checked(value);
            const auto strict = decodeBase64StrictChecked(value);
            check(!mime.ok && mime.data.empty() && !strict.ok && strict.data.empty(),
                "both base64 modes reject truncation, misplaced padding and data after padding");
            check(decodeBase64(value).empty(), "legacy base64 does not expose a partial damaged buffer");
        }
        for (const std::string value : {"QUJD#REVG", "Q U\tJ\r\nD#R!EVG", "#QUJDREVG!", "QUJDREVG\xFF"}) {
            const auto mime = decodeBase64Checked(value);
            const auto strict = decodeBase64StrictChecked(value);
            const auto legacy = decodeBase64(value);
            check(mime.ok && std::string(mime.data.begin(), mime.data.end()) == "ABCDEF" && legacy == mime.data,
                "MIME and legacy base64 keep ignoring non-alphabet bytes");
            check(!strict.ok && strict.data.empty(), "encoded-word base64 rejects MIME-only ignored bytes");
        }
        const auto ignored = decodeBase64Checked("#\r\n!\t");
        check(ignored.ok && ignored.data.empty(), "MIME input without significant base64 data is empty");
        const auto ignoredAfterPadding = decodeBase64Checked("Q#Q= !=\r\n");
        check(ignoredAfterPadding.ok && ignoredAfterPadding.data == std::vector<unsigned char>{'A'},
            "ignored MIME bytes may surround padding without becoming significant data");
        for (const std::string payload : {"QUJD#REVG", "QUJD REVG", "QUJD\tREVG", "QUJD=REVG", "QQ=", "QUJ", ""}) {
            const std::string word = "=?UTF-8?B?" + payload + "?=";
            check(parse(prefix + "Content-Disposition: attachment; filename=\"" + word + "\"").filename == word,
                "invalid base64 filename words are preserved instead of MIME-decoded");
            const auto header = EmlParser::decodeHeaderField("Subject: " + word + "\r\n", "Subject");
            check(!header.ok && header.text.empty(), "invalid base64 header words fail the strict header decoder");
        }
        const auto base64Subject = EmlParser::decodeHeaderField("Subject: =?UTF-8?B?QUJDREVG?=\r\n", "Subject");
        check(base64Subject.ok && base64Subject.text == "ABCDEF", "valid unpadded complete base64 header word still decodes");
        const auto base64PaddedSubject = EmlParser::decodeHeaderField("Subject: =?UTF-8?B?QUI=?=\r\n", "Subject");
        check(base64PaddedSubject.ok && base64PaddedSubject.text == "AB", "valid padded base64 header word still decodes");
        const auto foldedSubject = EmlParser::decodeHeaderField("subject: Folder\r\n Two\r\n", "Subject");
        check(foldedSubject.ok && foldedSubject.text == "Folder Two", "folded subject header is one readable line regardless of field case");
        const auto qSubject = EmlParser::decodeHeaderField("Subject: =?UTF-8?Q?Folder_Two?=\r\n", "Subject");
        check(qSubject.ok && qSubject.text == "Folder Two", "Q encoded subject decodes to the readable text");
        const auto cpSubject = EmlParser::decodeHeaderField("Subject: =?windows-1251?Q?=D2=E5=F1=F2?=\r\n", "Subject");
        check(cpSubject.ok && cpSubject.text == u8"Тест", "Windows-1251 subject is translated to Unicode");
        const auto unknownSubject = EmlParser::decodeHeaderField("Subject: =?koi8-r?Q?Test?=\r\n", "Subject");
        check(!unknownSubject.ok && unknownSubject.text.empty(), "unsupported subject charset is not guessed");
        const auto from = EmlParser::decodeHeaderField("From: =?UTF-8?Q?Folder_Two?= <a@example.invalid>\r\n", "From");
        check(from.ok && from.text == "Folder Two <a@example.invalid>", "sender line uses the same header decoder");
        {
            const fs::path rules = root / "subject_rules.conf";
            { std::ofstream out(rules); out << "EXPECTED|regex|^Folder Two$\nWIDE|wregex|.*\nПрочее|default|*\n"; }
            SubjectFolderResolver resolver(rules);
            std::string folder;
            check(resolver.load(), "load synthetic subject rules");
            check(resolver.tryResolve("Folder Two", folder) && folder == "EXPECTED", "plain subject matches its rule");
            check(resolver.tryResolve(u8"Тест", folder) && folder == "WIDE", "Unicode subject reaches a wide rule");
            check(!resolver.tryResolve(std::string("\xff"), folder), "invalid subject bytes do not throw");
        }

        const fs::path config = root / "groups.conf";
        { std::ofstream out(config); out << "ATL : .atl\nOTHER : *\n"; }
        AttachmentExporter exporter(root / "extension", {ExportMode::ByExtension, true}, config);
        check(exporter.loadGroups(), "load synthetic groups");
        check(exporter.exportAttachments("", "1", {{folded.filename, {'X'}}}), "export folded message succeeds");
        const auto group = root / "extension" / "ATL";
        check(read(group / "2009.ATL") == "X", "folded name retains case, correct group and content");
        check(exporter.exportAttachments("", "1", {{"empty.ATL", {}}}) && fs::is_regular_file(group / "empty.ATL") && fs::file_size(group / "empty.ATL") == 0, "zero-byte attachment is preserved as an empty file");
        check(exporter.exportAttachments("", "1", {{"2009.ATL", {'X'}}}) && !fs::exists(group / "2009-.ATL"), "existing same-name same-hash deduplication is preserved");
        std::ostringstream display;
        auto* saved = std::cout.rdbuf(display.rdbuf());
        const bool collisionOk = exporter.exportAttachments("", "1", {{"2009.ATL", {'Y'}}, {"2009.ATL", {'Z'}}});
        std::cout.rdbuf(saved);
        check(collisionOk && read(group / "2009-.ATL") == "Y" && read(group / "2009--.ATL") == "Z", "existing dash-before-extension collision mechanism is preserved");
        check(display.str().find("2009-.ATL") != std::string::npos && display.str().find("2009--.ATL") != std::string::npos, "display shows actual collision filenames");
        check(exporter.exportAttachments("", "2", {{"", {'A'}}, {"", {'B'}}}), "nameless attachments can be exported");
        const auto other = root / "extension" / "OTHER";
        check(read(other / "attachment.bin") == "A" && read(other / "attachment-.bin") == "B", "nameless attachments use existing unique-name mechanism");
        check(!fs::exists(other / "-") && !fs::exists(other / "--"), "empty names never become dash-only files");
        check(exporter.exportAttachments("", "3", {{"../escape.ATL", {'P'}}, {"C:\\sender\\local.ATL", {'W'}}}), "path-bearing names are converted to leaf filenames");
        check(read(group / "escape.ATL") == "P" && read(group / "local.ATL") == "W" && !fs::exists(root / "extension" / "escape.ATL"), "attachment paths cannot escape selected group");
        for (const auto mode : {ExportMode::ByExtension, ExportMode::BySubject}) {
            const auto base = root / (mode == ExportMode::ByExtension ? "no-dedup" : "subject");
            AttachmentExporter plain(base, {mode, false}, config);
            plain.loadGroups();
            check(plain.exportAttachments("subject", "4", {{"", {'A'}}, {"   ", {'B'}}, {"..", {'C'}}}), "invalid names are recoverable in both export modes without deduplication");
            const auto dir = mode == ExportMode::ByExtension ? base / "OTHER" : base / "subject" / "uid_4";
            check(read(dir / "attachment.bin") == "A" && read(dir / "attachment-.bin") == "B" && read(dir / "attachment--.bin") == "C", "fallback collisions never overwrite another unnamed attachment");
        }
        const auto blocked = root / "blocked";
        { std::ofstream out(blocked); out << "existing file"; }
        AttachmentExporter broken(blocked, {ExportMode::ByExtension, true}, config);
        broken.loadGroups();
        check(!broken.exportAttachments("", "5", {{"2009.ATL", {'X'}}}), "directory creation failure returns failure without terminating application");
        check(read(blocked) == "existing file", "failed export preserves original data");
        {
            AttachmentExporter bySubject(root / "by-subject", {ExportMode::BySubject, false}, config);
            check(bySubject.loadGroups(), "load groups for subject export");
            check(bySubject.exportAttachments("subject", "6", {{"2009.ATL", {'A'}}, {"2009.ATL", {'B'}}}), "subject export keeps both different same-named attachments");
            const auto uid6 = root / "by-subject" / "subject" / "uid_6";
            check(read(uid6 / "2009.ATL") == "A" && read(uid6 / "2009-.ATL") == "B", "subject-mode collision uses the existing hyphen");
            check(bySubject.exportAttachments("subject", "7", {{"2009.ATL", {'A'}}, {"2009.ATL", {'A'}}}), "subject export keeps both identical same-named attachments");
            const auto uid7 = root / "by-subject" / "subject" / "uid_7";
            check(read(uid7 / "2009.ATL") == "A" && read(uid7 / "2009-.ATL") == "A", "identical bytes in one letter still receive the next hyphen");
            check(bySubject.exportAttachments("subject", "7", {{"2009.ATL", {'A'}}, {"2009.ATL", {'A'}}}) && !fs::exists(uid7 / "2009--.ATL"), "repeating the same saved set does not add another hyphen");
            AttachmentExporter::setWriteFailureForTests(1);
            const bool partial = bySubject.exportAttachments("subject", "8", {{"2009.ATL", {'A'}}, {"2009.ATL", {'B'}}});
            AttachmentExporter::setWriteFailureForTests(-1);
            check(!partial && !fs::exists(root / "by-subject" / "subject" / "uid_8" / "2009.ATL"), "a failed later write removes files created for that attempt");
        }
        const std::string marker = "ATTACHMENT_NAMES_CHECKS=" + std::to_string(checks) + "/" + std::to_string(checks);
        std::cout << marker << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
