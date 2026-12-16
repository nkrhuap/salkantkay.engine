#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

std::string readTextFile(const std::string &filePath);
std::vector<uint32_t> readBinaryFile(const std::filesystem::path &file_path);
std::filesystem::path getExecutableDirectory();
