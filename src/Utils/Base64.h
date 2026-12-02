#pragma once
#include <string>
#include <vector>

struct Base64Result
{
    bool ok = false;
    std::vector<unsigned char> data;
};

// MIME bodies ignore non-alphabet characters. Padding must sit at the end of
// the significant data and match the length; unpadded data needs full quartets.
// An input without significant characters is a successful empty result.
// A damaged input returns ok == false and an empty buffer.
Base64Result decodeBase64Checked(const std::string& in);

// Encoded-words accept alphabet/padding only, without MIME's ignored bytes.
Base64Result decodeBase64StrictChecked(const std::string& in);

// Legacy MIME-compatible wrapper: empty and damaged input both yield {}.
std::vector<unsigned char> decodeBase64(const std::string& in);
