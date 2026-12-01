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

    static std::string reserveLeaf(std::vector<std::string>& reserved, const std::string& filename)
    {
        fs::path name(filename);
        std::string leaf = name.filename().string();
        const auto taken = [&](const std::string& candidate)
        {
            return std::find(reserved.begin(), reserved.end(), candidate) != reserved.end();
        };
        while (taken(leaf))
        {
            name = fs::path(name.stem().string() + "-" + name.extension().string());
            leaf = name.string();
        }
        reserved.push_back(leaf);
        return leaf;
    }

    bool AttachmentExporter::exportBySubject(
            const std::string& subjectUsed,
            const std::string& uid,
            const std::vector<ExportedAttachment>& attachments)
    {
        // ВАЖНО: папки создаём только если есть реальное вложение (как ты сделал)
        const std::string subjectDir = normalizeDirUtf8(subjectUsed);
        const fs::path mailDir = outRoot_ / subjectDir / ("uid_" + uid);
        std::error_code ec;
        const bool mailDirExisted = fs::exists(mailDir, ec);

        fs::create_directories(mailDir, ec);
        if (ec)
            return false;

        std::vector<std::string> reserved;
        std::vector<fs::path> created;
        bool ok = true;
        for (const auto& a : attachments)
        {
            const auto leaf = reserveLeaf(reserved, attachmentFilename(a.filename));
            fs::path outFile = mailDir / leaf;
            if (fs::exists(outFile, ec))
            {
                if (fs::is_regular_file(outFile, ec))
                {
                    const auto oldH = fileHash(outFile);
                    const auto newH = bytesHash(a.data);
                    if (!oldH.empty() && oldH == newH)
                        continue;
                }
                outFile = makeUnique(mailDir, fs::path(leaf));
            }
            if (!writeAttachment(outFile, a))
            {
                fs::remove(outFile, ec);
                ok = false;
                break;
            }
            created.push_back(outFile);
            std::cout << "[OK] " << outFile.string()
                      << " (" << a.data.size() << " bytes)\n";
        }
        if (!ok)
        {
            for (const auto& path : created)
                fs::remove(path, ec);
            if (!mailDirExisted)
                fs::remove(mailDir, ec);
        }
        return ok;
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

            if (fs::exists(dst) && (strategy_.dedupByHash || filename != a.filename || fs::is_directory(dst)))
            {
                const auto oldH = strategy_.dedupByHash && fs::is_regular_file(dst) ? fileHash(dst) : std::string();
                const auto newH = bytesHash(a.data);

                if (!oldH.empty() && oldH == newH)
                    continue; // имя+хеш совпали — пропуск

                dst = makeUnique(dir, name);
            }


            if (!writeAttachment(dst, a)) { ok = false; continue; }
            std::cout << "  ✔ "
                      << std::left << std::setw(25) << dst.filename().string()
                      << " (" << a.data.size() << " bytes)\n";

        }
        return ok;
    }

}
