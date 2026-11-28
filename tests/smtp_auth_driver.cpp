// Production SMTP transport; all inputs in the companion test are synthetic.
#include "Utils/SmtpClient.h"
#include "Utils/MailTransport.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

static void report(const SmtpClient::Session& session, const std::string& prefix) {
    std::cout << prefix << "ADVERTISED=" << session.authAdvertised << "\n"
              << prefix << "METHOD=" << session.authMethod << "\n"
              << prefix << "METHODS=";
    for (size_t i = 0; i < session.authMethods.size(); ++i) {
        if (i) std::cout << ',';
        std::cout << session.authMethods[i];
    }
    std::cout << "\n";
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    astra_mail::net::Settings limits;
    limits.dnsMs = limits.connectMs = 400;
    limits.smtpCommandMs = limits.ioIdleMs = 400;
    astra_mail::net::configure(limits);
    const std::string mode = argv[1];
    const char* suppliedUser = std::getenv("SMTP_AUTH_TEST_USER");
    const char* suppliedPass = std::getenv("SMTP_AUTH_TEST_PASSWORD");
    std::string user = suppliedUser ? suppliedUser : "synthetic-user@example.invalid";
    std::string pass = suppliedPass ? suppliedPass : "synthetic-password";
    if (mode == "nul-user") user += std::string("\0suffix", 7);
    if (mode == "nul-password") pass += std::string("\0suffix", 7);
    SmtpClient client("127.0.0.1", std::stoi(argv[2]));
    client.setCredentials(user, pass);
    SmtpClient::Session session;
    std::string error;
    bool ok = false;
    const auto start = std::chrono::steady_clock::now();
    if (mode == "cancel") {
        limits.smtpCommandMs = limits.ioIdleMs = 5000;
        astra_mail::net::configure(limits);
        std::thread operation([&]() { ok = client.openSession(session, error); });
        // The peer tells the Python harness when AUTH has actually arrived.
        std::string stop;
        std::getline(std::cin, stop);
        astra_mail::net::requestStop();
        operation.join();
        astra_mail::net::resetStop();
    } else {
        ok = client.openSession(session, error);
    }
    std::cout << "OK=" << ok << "\nERROR=" << error << "\nSOCKET_OPEN=" << (session.sock >= 0)
              << "\nELAPSED_MS=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - start).count() << "\n";
    report(session, "");
    const auto methods = session.authMethods;
    const auto method = session.authMethod;
    const bool advertised = session.authAdvertised;
    SmtpClient::closeSession(session);
    std::cout << "CLOSE_PRESERVES_METADATA=" << (methods == session.authMethods &&
        method == session.authMethod && advertised == session.authAdvertised) << "\n";
    if (mode == "reuse") {
        if (argc != 4) return 2;
        SmtpClient another("127.0.0.1", std::stoi(argv[3]));
        another.setCredentials(user, pass);
        const bool again = another.openSession(session, error);
        std::cout << "SECOND_OK=" << again << "\nSECOND_ERROR=" << error << "\n";
        report(session, "SECOND_");
        SmtpClient::closeSession(session);
    }
    return 0;
}
