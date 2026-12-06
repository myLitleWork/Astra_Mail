#pragma once

#include "core/contacts/ThunderbirdContactsImporter.h"
#include "menu/AttachmentExporter.h"
#include "Utils/EmlParser.h"

namespace astra_mail
{
    bool decodeIncomingText(const ParsedPart& part, const std::vector<uint8_t>& bytes, std::string& text);
    bool hasIncomingText(const std::string& text);

    struct IncomingAttachmentInfo
    {
        std::string filename;
        size_t bytes;
    };

    ExportedAttachment makeIncomingMessageText(
            const std::string& headers,
            const std::unordered_map<std::string, Contact>& contacts,
            const std::vector<IncomingAttachmentInfo>& attachments,
            const std::string& body);
}
