#pragma once
#include <string>
#include <vector>

struct Base64Result
{
    bool ok = false;
    std::vector<unsigned char> data;
};

// Whitespace is ignored. Padding must sit at the end and match the length.
// An empty or whitespace-only input is a successful empty result.
// A damaged input returns ok == false and an empty buffer.
Base64Result decodeBase64Checked(const std::string& in);

std::vector<unsigned char> decodeBase64(const std::string& in);
