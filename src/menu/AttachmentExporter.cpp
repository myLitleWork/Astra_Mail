#include "AttachmentExporter.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iomanip>


namespace astra_mail
{
    static std::string attachmentFilename(const std::string& raw)
    {
        // MIME supplies a filename, not a local path. Accept either sender's
        // path separator and keep the leaf inside the selected export folder.
        const auto slash = raw.find_last_of("/\\");
        std::string name = slash == std::string::npos ? raw : raw.substr(slash + 1);
        for (char& c : name)
            if (static_cast<unsigned char>(c) < 32 || c == 127 ||
                std::string(":*?\"<>|").find(c) != std::string::npos) c = '_';
        while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
        return name.empty() ? "attachment.bin" : name;
    }

    static int successesBeforeForcedFailure = -1;

    void AttachmentExporter::setWriteFailureForTests(int successesBeforeFailure)
    {
        successesBeforeForcedFailure = successesBeforeFailure;
    }

    static bool writeAttachment(const fs::path& path, const ExportedAttachment& attachment)
    {
        if (successesBeforeForcedFailure == 0)
        {
            std::cerr << "[Экспорт] Не удалось сохранить вложение: " << path.string() << '\n';
            return false;
        }
        if (successesBeforeForcedFailure > 0)
            --successesBeforeForcedFailure;

        std::ofstream out(path, std::ios::binary);
        if (out) {
            out.write(reinterpret_cast<const char*>(attachment.data.data()), attachment.data.size());
            out.close();
            if (out) return true;
        }
        std::cerr << "[Экспорт] Не удалось сохранить вложение: " << path.string() << '\n';
        return false;
    }

    AttachmentExporter::AttachmentExporter(
            fs::path outRoot,
            ExportStrategy strategy,
            fs::path attachmentGroupsFile)
            : outRoot_(std::move(outRoot))
            , strategy_(strategy)
            , groups_(std::move(attachmentGroupsFile))
    {
    }

    bool AttachmentExporter::loadGroups()
    {
        return groups_.load();
    }

// (оставил твою нормализацию максимально простой: не ломаю текущий стиль)
    std::string AttachmentExporter::normalizeDirUtf8(const std::string& s)
    {
        std::string r = s;
        for (char& c : r)
            if (c == '/' || c == '\\') c = '_';
        if (r.empty()) r = "NO_SUBJECT";
        if (r.size() > 64) r.resize(64);
        return r;
    }

    fs::path AttachmentExporter::makeUnique(const fs::path& dir, fs::path name)
    {
        // твоя логика (не трогаю)
        while (fs::exists(dir / name))
        {
            name = name.stem().string() + "-" + name.extension().string();
        }
        return dir / name;
    }

    std::string AttachmentExporter::fileHash(const fs::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        if (!f) return {};

        std::uint64_t h = 1469598103934665603ULL;
        char buf[4096];

        while (f.read(buf, sizeof(buf)) || f.gcount())
        {
            for (std::streamsize i = 0; i < f.gcount(); ++i)
            {
                h ^= (unsigned char)buf[i];
                h *= 1099511628211ULL;
            }
        }
        return std::to_string(h);
    }

    std::string AttachmentExporter::bytesHash(const std::vector<std::uint8_t>& data)
    {
        std::uint64_t h = 1469598103934665603ULL;
        for (auto b : data)
        {
            h ^= (unsigned char)b;
            h *= 1099511628211ULL;
        }
        return std::to_string(h);
    }

    bool AttachmentExporter::exportAttachments(
            const std::string& subjectUsed,
            const std::string& uid,
            const std::vector<ExportedAttachment>& attachments)
    {
        if (attachments.empty())
            return true;

        try
        {
            switch (strategy_.mode)
            {
                case ExportMode::BySubject:
                    return exportBySubject(subjectUsed, uid, attachments);
                case ExportMode::ByExtension:
                    return exportByExtension(attachments);
            }
        }
        catch (const fs::filesystem_error& e)
        {
            std::cerr << "[Экспорт] Ошибка сохранения вложений: " << e.what() << '\n';
        }
        return false;
    }

    bool AttachmentExporter::exportBySubject(
            const std::string& subjectUsed,
            const std::string& uid,
            const std::vector<ExportedAttachment>& attachments)
    {
        const std::string subjectDir = normalizeDirUtf8(subjectUsed);
        const fs::path mailDir = outRoot_ / subjectDir / ("uid_" + uid);
        std::error_code ec;
        const bool mailDirExisted = fs::exists(mailDir, ec);
        if (ec)
            return false;

        fs::create_directories(mailDir, ec);
        if (ec)
            return false;

        struct Rollback
        {
            const fs::path& dir;
            bool removeDir;
            std::vector<fs::path> created;
            bool complete = false;

            ~Rollback()
            {
                if (complete) return;
                // Cleanup must not hide the original filesystem exception.
                // Only absent candidates are registered here, never reused files.
                for (const auto& path : created)
                {
                    try { std::error_code ignored; fs::remove(path, ignored); }
                    catch (...) {}
                }
                if (removeDir)
                {
                    try { std::error_code ignored; fs::remove(dir, ignored); }
                    catch (...) {}
                }
            }
        } rollback{mailDir, !mailDirExisted, {}};

        std::vector<fs::path> assigned;
        for (const auto& a : attachments)
        {
            fs::path name(attachmentFilename(a.filename));
            fs::path outFile;
            bool reused = false;
            std::string newHash;
            for (;;)
            {
                outFile = mailDir / name;
                // One file can satisfy only one MIME part in this attempt.
                // Start at the original name on every retry so files from a
                // previous complete attempt can be reused without extra '-'.
                const bool exists = fs::exists(outFile, ec);
                if (ec) return false;
                bool taken = std::find(assigned.begin(), assigned.end(), outFile) != assigned.end();
                if (exists && !taken)
                {
                    // Different spellings can name the same file on a
                    // case-insensitive filesystem. Compare file identity too.
                    for (const auto& path : assigned)
                    {
                        taken = fs::equivalent(outFile, path, ec);
                        if (ec) return false;
                        if (taken) break;
                    }
                }
                if (!taken)
                {
                    if (!exists) break;

                    const bool regular = fs::is_regular_file(outFile, ec);
                    if (ec) return false;
                    if (regular)
                    {
                        if (newHash.empty()) newHash = bytesHash(a.data);
                        const auto oldHash = fileHash(outFile);
                        if (!oldHash.empty() && oldHash == newHash)
                        {
                            reused = true;
                            break;
                        }
                    }
                }
                name = fs::path(name.stem().string() + "-" + name.extension().string());
            }

            assigned.push_back(outFile);
            if (reused) continue;
            // Register before writing, including a possible partial file.
            rollback.created.push_back(outFile);
            if (!writeAttachment(outFile, a))
                return false;
            std::cout << "[OK] " << outFile.string()
                      << " (" << a.data.size() << " bytes)\n";
        }
        rollback.complete = true;
        return true;
    }

    bool AttachmentExporter::exportByExtension(
            const std::vector<ExportedAttachment>& attachments)
    {
        bool ok = true;
        for (const auto& a : attachments)
        {
            const auto filename = attachmentFilename(a.filename);
            const std::string folder = groups_.resolveFolderByFilename(filename);
            fs::path dir = outRoot_ / folder;
            fs::create_directories(dir);

            fs::path name(filename);
            fs::path dst = dir / name;

            if (a.isMessageText)
            {
                const auto hash = bytesHash(a.data);
                bool reused = false;
                while (fs::exists(dst))
                {
                    if (fs::is_regular_file(dst) && fileHash(dst) == hash)
                    {
                        reused = true;
                        break;
                    }
                    name = fs::path(name.stem().string() + "-" + name.extension().string());
                    dst = dir / name;
                }
                if (reused) continue;
            }
            else if (fs::exists(dst) && (strategy_.dedupByHash || filename != a.filename || fs::is_directory(dst)))
            {
                const auto oldH = strategy_.dedupByHash && fs::is_regular_file(dst) ? fileHash(dst) : std::string();
                const auto newH = bytesHash(a.data);

                if (!oldH.empty() && oldH == newH)
                    continue; // имя+хеш совпали — пропуск

                dst = makeUnique(dir, name);
            }


            if (!writeAttachment(dst, a))
            {
                if (a.isMessageText)
                {
                    std::error_code ignored;
                    fs::remove(dst, ignored);
                }
                ok = false;
                continue;
            }
            std::cout << "  ✔ "
                      << std::left << std::setw(25) << dst.filename().string()
                      << " (" << a.data.size() << " bytes)\n";

        }
        return ok;
    }

}
