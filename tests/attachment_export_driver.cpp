#include "menu/Commands/Mails/CmdExportUnreadToFolders.h"
#include "Utils/ImapClient.h"
#include "core/contacts/ContactsManager.h"
#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    if (argc != 4) return 2;
    try {
        using namespace astra_mail;
        const std::string kind = argv[1];
        const bool offline = kind.rfind("offline", 0) == 0;
        const bool bySubject = kind.find("subject") != std::string::npos;
        const ExportStrategy strategy{bySubject ? ExportMode::BySubject : ExportMode::ByExtension, !bySubject};
        const Contact contact{"accounting", "office@example.org", "Бухгалтерия", "Бухгалтерия"};
        if (!ContactsManager::instance().loadFromCache("synthetic", {{contact.key, contact}}, {}))
            return 3;
        if (kind == "online-subject-text-write-failed")
            AttachmentExporter::setWriteFailureForTests(2);
        struct ProbeReset {
            ~ProbeReset() { ImapClient::setAllocationProbeForTests(nullptr); }
        } reset;
        if (kind == "online-oom")
            ImapClient::setAllocationProbeForTests([](std::size_t) { return false; });
        else if (kind == "online-oom-once")
            ImapClient::setAllocationProbeForTests([](std::size_t) {
                static unsigned attempts = 0;
                return attempts++ != 0;
            });
        const bool ok = offline
            ? CmdExportUnreadToFolders::runExportFromLocalInbox(argv[3], strategy, &std::cout)
            : CmdExportUnreadToFolders::runExport("127.0.0.1", std::stoi(argv[2]),
                "synthetic@example.invalid", "synthetic-only", {ImapFolder("INBOX", "INBOX")},
                argv[3], strategy, &std::cout);
        std::cout << "EXPORT_OK=" << ok << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
