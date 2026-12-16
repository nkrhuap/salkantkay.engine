#include "utils.hpp"

#include <cstdint>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <system_error>
#endif

std::string readTextFile(const std::string &file_path) {
  std::ifstream infile(file_path);
  if (infile.is_open()) {
    std::stringstream buffer;
    buffer << infile.rdbuf();
    const std::string output{buffer.str()};
    infile.close();
    return output;
  }

  return std::string();
}

std::vector<uint32_t> readBinaryFile(const std::filesystem::path &file_path) {
  std::ifstream file(file_path, std::ios::ate | std::ios::binary);
  if (!file.is_open())
    return {};
  const auto file_pos = file.tellg();
  if (file_pos <= 0)
    return {};
  const size_t file_size = static_cast<size_t>(file_pos);
  std::vector<uint32_t> buffer((file_size + sizeof(uint32_t) - 1) /
                               sizeof(uint32_t));
  file.seekg(0);
  file.read(reinterpret_cast<char *>(buffer.data()),
            static_cast<std::streamsize>(file_size));
  file.close();

  return buffer;
}

std::filesystem::path getExecutableDirectory() {
#ifdef _WIN32
  std::wstring buffer(512, L'\0');
  for (;;) {
    const DWORD len = GetModuleFileNameW(
        nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (len == 0) {
      return std::filesystem::current_path();
    }
    if (len < buffer.size()) {
      buffer.resize(len);
      return std::filesystem::path(buffer).parent_path();
    }
    buffer.resize(buffer.size() * 2);
  }
#elif defined(__linux__)
  std::error_code ec;
  auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    return exe.parent_path();
  }
  return std::filesystem::current_path();
#else
  return std::filesystem::current_path();
#endif
}
