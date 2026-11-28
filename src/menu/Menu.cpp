#include "Menu.h"
#include "Utils/ConsoleInput.h"
#include "core/idle/IdleBackground.h"
#include "core/thunderbird/ThunderbirdSettings.h"
#include <thread>
#include <chrono>
#include <utility>

namespace astra_mail
{





    static void clearScreen()
    {
        // ANSI escape: очистка экрана + курсор в (1,1)
        std::cout << "\033[2J\033[H";
        std::cout.flush();
    }

    void Menu::showError(const std::string& msg)
    {
        clearScreen();
        std::cout << msg << "\n";
        std::cout.flush();
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    void Menu::add(std::unique_ptr<ICommand> cmd)
    {
        cmds_.push_back(std::move(cmd));
    }

    void Menu::printHeader()
    {
        std::cout << "====== "<< title_ << " ======\n";
        if (isRoot_)
        {
            const auto& tb = ThunderbirdSettings::instance();
            const auto identity = tb.identities().find(tb.active().identityId);
            if (identity != tb.identities().end())
                std::cout << "Выбранный ящик: " << identity->second.email << "\n"
                          << (tb.hasMailPassword() ? "Аккаунт разблокирован.\n"
                              : "Аккаунт заблокирован. Настройки → Почтовый аккаунт → Разблокировать текущий почтовый аккаунт.\n");
        }
    }


    CommandResult Menu::run()
    {
        while (std::cin.good())
        {
            clearScreen();

            const auto result = runMainMenu();
            // Only the root consumes a return-to-main request. Submenus pass it
            // through CmdOpenMenu without reopening any of the parent selectors.
            if (result == CommandResult::ReturnToMainMenu && isRoot_)
                continue;
            if (result != CommandResult::Continue)
                return result;
        }
        return CommandResult::ExitMenu;
    }



    CommandResult Menu::runMainMenu()
    {
        clearScreen();
        printHeader();
        printItems();

        auto cOpt = readChoice();
        if (!std::cin.good()) return CommandResult::ExitMenu;
        if (!cOpt)
        {
            if (wasBlankInput())
                return CommandResult::Continue;  // Enter без ввода — обновить меню
            showError("Неверный выбор");
            return CommandResult::Continue;
        }

        int c = *cOpt;
        if (c == 0)
            return CommandResult::ExitMenu;

        if (c < 1 || c > (int)cmds_.size())
        {
            showError("Неверный выбор");
            return CommandResult::Continue;
        }

        IdleBackground::instance().resetTimer();

        auto res = cmds_[c - 1]->execute();
        if (!std::cin.good()) return CommandResult::ExitMenu;
        return res;
    }



    void Menu::printItems()
    {
        for (size_t i = 0; i < cmds_.size(); ++i)
            std::cout << (i + 1) << ". " << cmds_[i]->title() << "\n";

      if(isRoot_)
        std::cout << "0. Выход\n";
    }



    optional<int> Menu::readChoice()
    {
        std::cout << "Выбор: ";
        std::cout.flush();

        std::string s;
        lastInput_.clear();
        if (!readConsoleLine(s))
            return std::experimental::nullopt;

        lastInput_ = s;

        // Пустой ввод (только Enter) — выход из фонового экрана
        if (s.find_first_not_of(" \t\n\r") == std::string::npos)
            return std::experimental::nullopt;

        try
        {
            size_t pos = 0;
            int v = std::stoi(s, &pos);

            // запрет "12abc"
            while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
            if (pos != s.size()) return std::experimental::nullopt;

            return v;
        }
        catch (...)
        {
            return std::experimental::nullopt;
        }
    }

    Menu::Menu(std::string title, bool isRoot)
    : title_{std::move(title)}, isRoot_{isRoot}
    {

    }

    void Menu::clear() {
        cmds_.clear();
    }


}
