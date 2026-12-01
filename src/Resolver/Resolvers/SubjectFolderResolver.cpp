#include "SubjectFolderResolver.h"

#include <fstream>
#include <codecvt>
#include <locale>
#include <utility>

std::string SubjectFolderResolver::trim(const std::string& s)
{
    const char* ws = " \t\r\n";
    auto b = s.find_first_not_of(ws);
    auto e = s.find_last_not_of(ws);
    if (b == std::string::npos)
        return {};
    return s.substr(b, e - b + 1);
}

bool SubjectFolderResolver::utf8ToWstring(const std::string& s, std::wstring& out)
{
    try
    {
        std::wstring_convert<std::codecvt_utf8<wchar_t>> conv;
        out = conv.from_bytes(s);
        return true;
    }
    catch (...)
    {
        out.clear();
        return false;
    }
}


SubjectFolderResolver::SubjectFolderResolver(fs::path  rulesFile)
        : rulesFile_(std::move(rulesFile))
{
}

bool SubjectFolderResolver::load()
{
    rules_.clear();

    std::ifstream in(rulesFile_);
    if (!in)
        return false;

    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
            continue;

        auto p1 = line.find('|');
        auto p2 = line.find('|', p1 + 1);
        if (p1 == std::string::npos || p2 == std::string::npos)
            continue;

        std::string folder = trim(line.substr(0, p1));
        std::string type   = trim(line.substr(p1 + 1, p2 - p1 - 1));
        std::string patt   = trim(line.substr(p2 + 1));

        Rule r;
        r.folder = folder;

        try
        {
            if (type == "regex")
            {
                r.type = RuleType::Regex;
                r.re = std::regex(patt, std::regex::icase);
            }
            else if (type == "wregex")
            {
                std::wstring pattern;
                if (!utf8ToWstring(patt, pattern))
                    continue;
                r.type = RuleType::WRegex;
                r.wre = std::wregex(pattern, std::regex::icase);
            }
            else if (type == "default")
            {
                r.type = RuleType::Default;
            }
            else
                continue;
        }
        catch (...)
        {
            // битое правило — просто пропускаем
            continue;
        }

        rules_.push_back(std::move(r));
    }

    return !rules_.empty();
}

std::string SubjectFolderResolver::resolve(const std::string& subject) const
{
    std::string folder;
    if (!tryResolve(subject, folder))
        return {};
    return folder;
}

bool SubjectFolderResolver::tryResolve(const std::string& subject, std::string& folder) const
{
    std::wstring subjectW;
    bool wideReady = false;

    for (const auto& r : rules_)
    {
        switch (r.type)
        {
            case RuleType::Regex:
                if (std::regex_search(subject, r.re))
                {
                    folder = r.folder;
                    return true;
                }
                break;

            case RuleType::WRegex:
                if (!wideReady)
                {
                    if (!utf8ToWstring(subject, subjectW))
                        return false;
                    wideReady = true;
                }
                if (std::regex_search(subjectW, r.wre))
                {
                    folder = r.folder;
                    return true;
                }
                break;

            case RuleType::Default:
                folder = r.folder;
                return true;
        }
    }

    folder = "Прочее";
    return true;
}
