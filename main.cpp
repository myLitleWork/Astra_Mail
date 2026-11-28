#include "menu/MenuCreator.h"
#include "AstraMailVersion.h"
#include "core/thunderbird/ThunderbirdSettings.h"
#include "menu/StartupProfileLoader.h"
#include "core/idle/IdleBackground.h"
#include "core/mail/MailNetworkSettings.h"
#include "Configs/Confg/ConfigBootstrap.h"
#include "Utils/Utils.h"

#include <string>
#include <cstdio>
#include <exception>





bool runStartup()
{
    astra_mail::TbProfile profile;
    while (std::cin.good())
    {
        if (!tryLoadSavedProfile(profile))
        {
            if (!std::cin.good()) return false;
            if (!astra_mail::profileSetupMenu()) continue;
        }
        if (!std::cin.good()) return false;
        // Account selection already applied the profile and opened its PIN menu.
        // Reloading the cache here would clear that password and ask a second time.
        if (!ThunderbirdSettings::instance().hasMailPassword() && !astra_mail::pinMenu()) continue;
        if (!std::cin.good()) return false;

        if (!astra_mail::checkServersSilent())
        {
            std::cout << "[Старт] Нет соединения с серверами. Проверку можно выполнить в меню Система 2.\n";
            astra_mail::my::pause();
        }
        return std::cin.good();
    }
    return false;
}

static int inputExitCode()
{
    if (std::cin.bad() || std::ferror(stdin) || (std::cin.fail() && !std::cin.eof()))
    {
        std::cerr << "Ошибка чтения ввода. Программа завершена.\n";
        return 1;
    }
    if (std::cin.eof())
        std::cout << "\nВвод завершён. Программа завершена.\n";
    return 0;
}


int main(int argc, char** argv)
{
    using namespace astra_mail;
    if (argc == 2 && std::string(argv[1]) == "--version") {
        std::cout << ASTRA_MAIL_APP_VERSION << "\n";
        return 0;
    }
    setlocale(LC_ALL, "");

    try
    {
        config::ensureSubjectRules(false);
        config::ensureAttachmentGroups(false);
        config::ensureOutgoingSubjectRules(false);
        config::ensureIdleSettings(false);
        net::configure(loadMailNetworkSettings()); // Also ensures network_settings.conf.
        config::ensureLocalMailSettings(false);
        config::ensureLocalContacts(false);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[Старт] Не удалось подготовить настройки: " << error.what() << "\n";
        return 1;
    }

    if (!runStartup()) return inputExitCode();

    astra_mail::IdleBackground::instance().start();

    auto  menu = menu::createMainMenu();
    menu->run();

    astra_mail::IdleBackground::instance().stop();
    return inputExitCode();
}
