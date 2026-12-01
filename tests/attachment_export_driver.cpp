#include "menu/Commands/Mails/CmdExportUnreadToFolders.h"
#include <iostream>

int main(int argc, char** argv)
{
    if (argc != 4) return 2;
    try {
        using namespace astra_mail;
        const ExportStrategy strategy{ExportMode::ByExtension, true};
        const bool ok = std::string(argv[1]) == "offline"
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
