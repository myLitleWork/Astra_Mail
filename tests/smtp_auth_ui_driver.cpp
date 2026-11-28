// Calls the real server-check command using an in-memory synthetic account.
#include "menu/StartupProfileLoader.h"
#include "core/profile/LocalProfileCache.h"
#include "Utils/MailTransport.h"
#include "Utils/SensitiveString.h"
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const char* suppliedUser = std::getenv("SMTP_AUTH_TEST_USER");
    const char* suppliedPass = std::getenv("SMTP_AUTH_TEST_PASSWORD");
    if (!suppliedUser || !suppliedPass) return 2;
    std::string password = suppliedPass;
    astra_mail::ClearSensitiveOnExit wipePassword{password};
    astra_mail::net::Settings limits;
    limits.connectMs = limits.smtpCommandMs = limits.imapCommandMs = limits.ioIdleMs = 800;
    astra_mail::net::configure(limits);
    astra_mail::TbProfile profile;
    profile.id = "synthetic-smtp-auth-ui";
    astra_mail::LocalMailSettings settings;
    settings.profileId = profile.id;
    settings.accountId = "synthetic-smtp-auth-ui";
    settings.email = settings.userName = suppliedUser;
    settings.smtpHost = settings.imapHost = "127.0.0.1";
    settings.smtpPort = std::stoi(argv[1]);
    settings.imapPort = std::stoi(argv[2]);
    auto& account = ThunderbirdSettings::instance();
    if (!account.loadFromLocalCache(profile, settings) || !account.setMailPassword(password)) return 3;
    const bool ok = astra_mail::checkServers();
    std::cout << "UI_CHECK_OK=" << ok << "\n";
    return 0;
}
