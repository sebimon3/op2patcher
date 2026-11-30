#pragma once

#ifndef _WIN32
#error The renderer requires Windows.
#endif

#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <winnt.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rendererimage {

struct FileIdentity {
  DWORD volume_serial = 0;
  ULONGLONG file_index = 0;
  ULONGLONG size = 0;
};

struct FileInfo {
  FileIdentity identity;
  std::array<unsigned char, 32> sha256{};
  std::wstring final_path;
};

class LockedFile {
 public:
  LockedFile() = default;
  ~LockedFile();
  LockedFile(const LockedFile&) = delete;
  LockedFile& operator=(const LockedFile&) = delete;
  LockedFile(LockedFile&& other) noexcept;
  LockedFile& operator=(LockedFile&& other) noexcept;

  HANDLE handle() const { return handle_; }
  const FileInfo& info() const { return info_; }
  explicit operator bool() const { return handle_ != INVALID_HANDLE_VALUE; }
  void reset();

 private:
  friend bool open_locked_file(const std::wstring&, LockedFile&, std::wstring&);
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  FileInfo info_;
};

struct PeInfo {
  USHORT machine = 0;
  USHORT optional_magic = 0;
  DWORD size_of_image = 0;
};

struct RemoteModule {
  HMODULE base = nullptr;
  DWORD size_of_image = 0;
  std::wstring path;
  FileInfo file;
};

std::wstring last_error_text(DWORD error = GetLastError());
std::wstring module_path(HMODULE module = nullptr);
std::wstring directory_of(const std::wstring& path);
std::wstring join_path(const std::wstring& directory, const std::wstring& leaf);
std::wstring canonical_path(const std::wstring& path);
bool path_equal(const std::wstring& left, const std::wstring& right);
bool parse_hex_digest(const std::wstring& text, std::array<unsigned char, 32>& digest);
bool same_file_identity(const FileIdentity& left, const FileIdentity& right);
bool same_file_content(const FileInfo& left, const FileInfo& right);
bool open_locked_file(const std::wstring& path, LockedFile& file, std::wstring& error);
bool read_pe_file(const std::wstring& path, PeInfo& info, std::wstring& error);
bool read_remote_pe(HANDLE process, uintptr_t base, PeInfo& info, std::wstring& error);
bool find_remote_module(HANDLE process, const std::wstring& expected_path, RemoteModule& module, std::wstring& error);
bool inspect_remote_module(HANDLE process, HMODULE base, RemoteModule& module, std::wstring& error);
bool is_checked_range(uintptr_t base, size_t size, uintptr_t address, size_t length);
}  // namespace rendererimage
