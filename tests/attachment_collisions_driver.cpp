#include "menu/AttachmentExporter.h"
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>

using namespace astra_mail;

static int checks = 0;
static void check(bool ok, const char* label)
{
    if (!ok) throw std::runtime_error(label);
    ++checks;
    std::cout << "PASS " << label << '\n';
}

static void write(const fs::path& path, const std::string& data)
{
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << data;
    out.close();
    if (!out) throw std::runtime_error("cannot create synthetic fixture");
}

static std::map<std::string, std::string> snapshot(const fs::path& dir)
{
    std::map<std::string, std::string> files;
    for (const auto& entry : fs::directory_iterator(dir))
    {
        const auto name = entry.path().filename().string();
        if (fs::is_directory(entry.path()))
        {
            files[name + "/"] = "";
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        if (!in) throw std::runtime_error("cannot read synthetic result");
        files[name] = {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
    return files;
}

struct ForcedWriteFailure
{
    explicit ForcedWriteFailure(int successfulWrites)
    {
        AttachmentExporter::setWriteFailureForTests(successfulWrites);
    }
    ~ForcedWriteFailure() { AttachmentExporter::setWriteFailureForTests(-1); }
};

static bool repeatWithoutWrites(AttachmentExporter& exporter, const std::string& uid,
                                const std::vector<ExportedAttachment>& attachments)
{
    ForcedWriteFailure failure(0);
    return exporter.exportAttachments("subject", uid, attachments);
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try
    {
        const fs::path root(argv[1]);
        fs::create_directories(root);
        const auto config = root / "groups.conf";
        write(config, "ATL : .atl\nOTHER : *\n");
        const auto subjectRoot = root / "subject-mode";
        AttachmentExporter subject(subjectRoot, {ExportMode::BySubject, false}, config);
        check(subject.loadGroups(), "load synthetic groups for subject mode");
        const auto mail = [&](const std::string& uid) { return subjectRoot / "subject" / ("uid_" + uid); };

        {
            const auto dir = mail("old-identical");
            write(dir / "2009.ATL", "OLD");
            const std::vector<ExportedAttachment> parts = {{"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "OLD"}, {"2009-.ATL", "N"}, {"2009--.ATL", "N"}};
            check(subject.exportAttachments("subject", "old-identical", parts), "old file and two identical parts export successfully");
            check(snapshot(dir) == expected, "old file plus both identical MIME parts retain separate paths");
            check(repeatWithoutWrites(subject, "old-identical", parts), "repeat with old file reuses both actual assigned paths");
            check(snapshot(dir) == expected, "repeat with old file adds no hyphen or extra file");
        }
        {
            const auto dir = mail("case-alias");
            fs::create_directories(dir);
            write(dir / "case-probe", "probe");
            const bool insensitive = fs::exists(dir / "CASE-PROBE");
            fs::remove(dir / "case-probe");
            const std::vector<ExportedAttachment> parts = {{"A.ATL", {'N'}}, {"a.atl", {'N'}}};
            const std::map<std::string, std::string> expected = {
                {"A.ATL", "N"}, {insensitive ? "a-.atl" : "a.atl", "N"}};
            check(subject.exportAttachments("subject", "case-alias", parts), "case variants export successfully on the current filesystem");
            check(snapshot(dir) == expected, "case variants preserve both MIME parts according to filesystem identity");
            check(repeatWithoutWrites(subject, "case-alias", parts), "case variants repeat without writes");
            check(snapshot(dir) == expected, "case variants do not add extra hyphens on repeat");
        }
        {
            const auto dir = mail("file-alias");
            write(dir / "A.ATL", "N");
            std::error_code linkError;
            fs::create_hard_link(dir / "A.ATL", dir / "alias.ATL", linkError);
            if (!linkError)
            {
                const std::vector<ExportedAttachment> parts = {{"A.ATL", {'N'}}, {"alias.ATL", {'N'}}};
                const std::map<std::string, std::string> expected = {
                    {"A.ATL", "N"}, {"alias.ATL", "N"}, {"alias-.ATL", "N"}};
                check(subject.exportAttachments("subject", "file-alias", parts), "filesystem aliases cannot satisfy two MIME parts");
                check(snapshot(dir) == expected, "existing aliases survive while the second part gets its own file");
                check(repeatWithoutWrites(subject, "file-alias", parts), "filesystem identity comparison repeats without writes");
                check(snapshot(dir) == expected, "filesystem aliases do not accumulate extra files on repeat");
            }
            else
                std::cout << "SKIP hard-link identity fixture: filesystem does not support hard links\n";
        }
        {
            const auto dir = mail("old-chain");
            write(dir / "2009.ATL", "OLD");
            write(dir / "2009-.ATL", "N");
            write(dir / "2009--.ATL", "OTHER");
            const std::vector<ExportedAttachment> parts = {{"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "OLD"}, {"2009-.ATL", "N"}, {"2009--.ATL", "OTHER"}, {"2009---.ATL", "N"}};
            check(subject.exportAttachments("subject", "old-chain", parts), "collision scan can reuse one older matching candidate");
            check(snapshot(dir) == expected, "matching candidate is reused once and unrelated candidates survive");
            check(repeatWithoutWrites(subject, "old-chain", parts), "repeat searches through mismatching older candidates without writes");
            check(snapshot(dir) == expected, "repeated collision chain stays stable");
        }
        {
            const auto dir = mail("identical");
            const std::vector<ExportedAttachment> parts = {
                {"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "N"}, {"2009-.ATL", "N"}, {"2009--.ATL", "N"}};
            check(subject.exportAttachments("subject", "identical", parts), "three identical parts export successfully");
            check(snapshot(dir) == expected, "each identical part has a separate file");
            check(repeatWithoutWrites(subject, "identical", parts), "repeating three identical parts requires no writes");
            check(snapshot(dir) == expected, "repeating three identical parts preserves the complete set");
        }
        {
            const auto dir = mail("different");
            write(dir / "2009.ATL", "OLD");
            const std::vector<ExportedAttachment> parts = {
                {"2009.ATL", {'X'}}, {"2009.ATL", {'Y'}}, {"2009.ATL", {'X'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "OLD"}, {"2009-.ATL", "X"}, {"2009--.ATL", "Y"}, {"2009---.ATL", "X"}};
            check(subject.exportAttachments("subject", "different", parts), "different and repeated bytes export behind an old file");
            check(snapshot(dir) == expected, "collision paths retain exact ordered bytes for every part");
            check(repeatWithoutWrites(subject, "different", parts), "mixed-byte set repeats without any write");
            check(snapshot(dir) == expected, "mixed-byte repeat preserves old and new contents");
        }
        {
            const auto dir = mail("crossed");
            write(dir / "2009.ATL", "OLD");
            const std::vector<ExportedAttachment> parts = {
                {"2009.ATL", {'N'}}, {"2009-.ATL", {'M'}}, {"2009.ATL", {'N'}},
                {"2009--.ATL", {'Z'}}, {"2009-.ATL", {'M'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "OLD"}, {"2009-.ATL", "N"}, {"2009--.ATL", "M"},
                {"2009---.ATL", "N"}, {"2009----.ATL", "Z"}, {"2009-----.ATL", "M"}};
            check(subject.exportAttachments("subject", "crossed", parts), "original hyphens and generated collision names can overlap");
            check(snapshot(dir) == expected, "overlapping original names cannot reuse another part's destination");
            check(repeatWithoutWrites(subject, "crossed", parts), "overlapping original names repeat without writes");
            check(snapshot(dir) == expected, "overlapping names do not accumulate extra hyphens on repeat");
        }
        {
            const auto dir = mail("normalized");
            const std::vector<ExportedAttachment> parts = {
                {"../2009.ATL", {'N'}}, {"C:\\sender\\2009.ATL", {'N'}}, {"nested/2009.ATL", {'P'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "N"}, {"2009-.ATL", "N"}, {"2009--.ATL", "P"}};
            check(subject.exportAttachments("subject", "normalized", parts), "sender paths are normalized before collision selection");
            check(snapshot(dir) == expected, "normalized identical leaves retain every MIME part");
            check(!fs::exists(dir.parent_path() / "2009.ATL"), "normalized sender path stays inside this message directory");
            check(repeatWithoutWrites(subject, "normalized", parts) && snapshot(dir) == expected, "normalized paths repeat without extra writes or files");
        }
        {
            const auto dir = mail("empty");
            const std::vector<ExportedAttachment> parts = {
                {"", {}}, {"..", {}}, {"  ", {}}, {"empty.ATL", {}}, {"empty.ATL", {}}};
            const std::map<std::string, std::string> expected = {
                {"attachment.bin", ""}, {"attachment-.bin", ""}, {"attachment--.bin", ""},
                {"empty.ATL", ""}, {"empty-.ATL", ""}};
            check(subject.exportAttachments("subject", "empty", parts), "empty raw files and fallback names export successfully");
            check(snapshot(dir) == expected, "zero-byte MIME parts retain separate fallback and ordinary filenames");
            check(repeatWithoutWrites(subject, "empty", parts), "zero-byte and fallback files repeat without writes");
            check(snapshot(dir) == expected, "zero-byte repeat preserves every part without dash-only names");
        }
        {
            const auto dir = mail("directory");
            fs::create_directories(dir / "2009.ATL");
            const std::vector<ExportedAttachment> parts = {{"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}};
            const std::map<std::string, std::string> expected = {
                {"2009.ATL/", ""}, {"2009-.ATL", "N"}, {"2009--.ATL", "N"}};
            check(subject.exportAttachments("subject", "directory", parts), "an existing directory is skipped as an occupied filename");
            check(snapshot(dir) == expected, "existing directory and both parts survive collision resolution");
            check(repeatWithoutWrites(subject, "directory", parts) && snapshot(dir) == expected, "directory collision repeats without writes or extra hyphens");
        }
        {
            bool ok;
            {
                ForcedWriteFailure failure(1);
                ok = subject.exportAttachments("subject", "rollback-new", {{"2009.ATL", {'X'}}, {"2009.ATL", {'Y'}}});
            }
            check(!ok, "a later forced write failure reports failure");
            check(!fs::exists(mail("rollback-new")), "failed new message removes its created file and empty message directory");
        }
        {
            const auto dir = mail("rollback-existing");
            write(dir / "2009.ATL", "OLD");
            write(dir / "2009-.ATL", "N");
            const auto before = snapshot(dir);
            const std::vector<ExportedAttachment> parts = {
                {"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}, {"2009.ATL", {'N'}}};
            bool ok;
            {
                ForcedWriteFailure failure(1);
                ok = subject.exportAttachments("subject", "rollback-existing", parts);
            }
            check(!ok, "late write failure after a reused and a new file reports failure");
            check(snapshot(dir) == before, "rollback preserves both preexisting mismatching and reused files");
            check(subject.exportAttachments("subject", "rollback-existing", parts), "retry after rollback can save the complete message");
            const std::map<std::string, std::string> expected = {
                {"2009.ATL", "OLD"}, {"2009-.ATL", "N"}, {"2009--.ATL", "N"}, {"2009---.ATL", "N"}};
            check(snapshot(dir) == expected, "successful retry restores both missing parts with stable names");
            check(repeatWithoutWrites(subject, "rollback-existing", parts) && snapshot(dir) == expected, "full retry remains stable after a rolled-back attempt");
        }
        {
            const auto dir = mail("rollback-metadata");
            write(dir / "2009.ATL", "OLD");
            write(dir / "2009-.ATL", "N");
            const auto before = snapshot(dir);
            // Both Windows and Astra reject a single filename longer than 255 bytes.
            const std::vector<ExportedAttachment> parts = {
                {"2009.ATL", {'N'}}, {"fresh.ATL", {'X'}}, {std::string(300, 'x') + ".ATL", {'Y'}}};
            check(!subject.exportAttachments("subject", "rollback-metadata", parts), "late filesystem failure reports failure");
            check(snapshot(dir) == before, "filesystem failure rolls back only new files and retains reused files");
            check(!subject.exportAttachments("subject", "rollback-metadata-new", {{"fresh.ATL", {'X'}}, parts.back()}), "filesystem failure in a new message reports failure");
            check(!fs::exists(mail("rollback-metadata-new")), "filesystem failure removes a newly created message directory");
        }
        {
            AttachmentExporter extension(root / "extension-mode", {ExportMode::ByExtension, true}, config);
            check(extension.loadGroups(), "load synthetic groups for extension mode");
            const std::vector<ExportedAttachment> parts = {{"2009.ATL", {'X'}}, {"2009.ATL", {'X'}}};
            check(extension.exportAttachments("", "1", parts), "extension mode still accepts identical same-name parts");
            const auto dir = root / "extension-mode" / "ATL";
            const std::map<std::string, std::string> expected = {{"2009.ATL", "X"}};
            check(snapshot(dir) == expected, "extension mode retains its original name-plus-hash deduplication");
            {
                ForcedWriteFailure failure(0);
                check(extension.exportAttachments("", "1", parts), "extension-mode deduplication repeats without writes");
            }
            check(snapshot(dir) == expected, "extension-mode duplicate retry adds no file");
            check(extension.exportAttachments("", "1", {{"2009.ATL", {'Y'}}}), "extension mode still accepts different bytes under the same name");
            check(snapshot(dir) == std::map<std::string, std::string>{{"2009.ATL", "X"}, {"2009-.ATL", "Y"}}, "extension mode keeps its dash-before-extension collision rule");
        }
        std::cout << "ATTACHMENT_COLLISIONS_CHECKS=" << checks << '/' << checks << '\n';
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
