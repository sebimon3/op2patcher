#include "renderer_image.h"

#include <algorithm>
#include <cwchar>
#include <limits>
#include <memory>

namespace rendererimage {
namespace {

bool read_at(HANDLE file, LARGE_INTEGER offset, void* buffer, DWORD size) {
  if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) return false;
  DWORD read = 0;
  return ReadFile(file, buffer, size, &read, nullptr) && read == size;
}

bool get_file_info(HANDLE handle, FileInfo& info, std::wstring& error) {
  BY_HANDLE_FILE_INFORMATION before{};
  if (!GetFileInformationByHandle(handle, &before)) {
    error = L"GetFileInformationByHandle failed: " + last_error_text();
    return false;
  }

  LARGE_INTEGER size{};
  if (!GetFileSizeEx(handle, &size) || size.QuadPart < 0) {
    error = L"GetFileSizeEx failed: " + last_error_text();
    return false;
  }

  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  DWORD object_bytes = 0;
  DWORD result_bytes = 0;
  DWORD digest_bytes = 0;
  std::vector<unsigned char> object;
  bool ok = false;
  NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  if (status < 0) {
    error = L"BCryptOpenAlgorithmProvider(SHA-256) failed: " + std::to_wstring(static_cast<unsigned long>(status));
    goto done;
  }
  status = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_bytes), sizeof(object_bytes), &result_bytes, 0);
  if (status < 0 || result_bytes != sizeof(object_bytes)) {
    error = L"BCryptGetProperty(BCRYPT_OBJECT_LENGTH) failed";
    goto done;
  }
  status = BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&digest_bytes), sizeof(digest_bytes), &result_bytes, 0);
  if (status < 0 || result_bytes != sizeof(digest_bytes) || digest_bytes != info.sha256.size()) {
    error = L"BCryptGetProperty(BCRYPT_HASH_LENGTH) returned an unexpected size";
    goto done;
  }
  object.resize(object_bytes);
  status = BCryptCreateHash(algorithm, &hash, object.data(), object_bytes, nullptr, 0, 0);
  if (status < 0) {
    error = L"BCryptCreateHash failed";
    goto done;
  }

  if (!SetFilePointerEx(handle, LARGE_INTEGER{}, nullptr, FILE_BEGIN)) {
    error = L"Could not rewind file before hashing: " + last_error_text();
    goto done;
  }
  {
    std::array<unsigned char, 64 * 1024> buffer{};
    ULONGLONG remaining = static_cast<ULONGLONG>(size.QuadPart);
    while (remaining != 0) {
      DWORD requested = static_cast<DWORD>(std::min<ULONGLONG>(remaining, buffer.size()));
      DWORD got = 0;
      if (!ReadFile(handle, buffer.data(), requested, &got, nullptr) || got != requested) {
        error = L"ReadFile while hashing failed: " + last_error_text();
        goto done;
      }
      status = BCryptHashData(hash, buffer.data(), got, 0);
      if (status < 0) {
        error = L"BCryptHashData failed";
        goto done;
      }
      remaining -= got;
    }
  }
  status = BCryptFinishHash(hash, info.sha256.data(), static_cast<ULONG>(info.sha256.size()), 0);
  if (status < 0) {
    error = L"BCryptFinishHash failed";
    goto done;
  }

  {
    BY_HANDLE_FILE_INFORMATION after{};
    LARGE_INTEGER after_size{};
    if (!GetFileInformationByHandle(handle, &after) || !GetFileSizeEx(handle, &after_size)) {
      error = L"Could not recheck file identity after hashing: " + last_error_text();
      goto done;
    }
    if (before.dwVolumeSerialNumber != after.dwVolumeSerialNumber ||
        before.nFileIndexHigh != after.nFileIndexHigh || before.nFileIndexLow != after.nFileIndexLow ||
        before.ftLastWriteTime.dwHighDateTime != after.ftLastWriteTime.dwHighDateTime ||
        before.ftLastWriteTime.dwLowDateTime != after.ftLastWriteTime.dwLowDateTime ||
        after_size.QuadPart != size.QuadPart) {
      error = L"File identity or contents changed while hashing";
      goto done;
    }
  }

  info.identity.volume_serial = before.dwVolumeSerialNumber;
  info.identity.file_index = (static_cast<ULONGLONG>(before.nFileIndexHigh) << 32) | before.nFileIndexLow;
  info.identity.size = static_cast<ULONGLONG>(size.QuadPart);
  {
    DWORD needed = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0) {
      error = L"GetFinalPathNameByHandleW failed: " + last_error_text();
      goto done;
    }
    std::vector<wchar_t> path(needed + 1);
    DWORD written = GetFinalPathNameByHandleW(handle, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (written == 0 || written >= path.size()) {
      error = L"GetFinalPathNameByHandleW returned an invalid path: " + last_error_text();
      goto done;
    }
    info.final_path = canonical_path(path.data());
  }
  ok = true;

done:
  if (hash) BCryptDestroyHash(hash);
  if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
  return ok;
}

bool read_exact_remote(HANDLE process, uintptr_t address, void* buffer, SIZE_T size) {
  SIZE_T got = 0;
  return ReadProcessMemory(process, reinterpret_cast<const void*>(address), buffer, size, &got) && got == size;
}

}  // namespace

LockedFile::~LockedFile() { reset(); }

LockedFile::LockedFile(LockedFile&& other) noexcept : handle_(other.handle_), info_(std::move(other.info_)) {
  other.handle_ = INVALID_HANDLE_VALUE;
}

LockedFile& LockedFile::operator=(LockedFile&& other) noexcept {
  if (this != &other) {
    reset();
    handle_ = other.handle_;
    info_ = std::move(other.info_);
    other.handle_ = INVALID_HANDLE_VALUE;
  }
  return *this;
}

void LockedFile::reset() {
  if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
  handle_ = INVALID_HANDLE_VALUE;
  info_ = {};
}

std::wstring last_error_text(DWORD error) {
  if (error == 0) return L"no Win32 error was set";
  wchar_t* text = nullptr;
  DWORD count = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                               nullptr, error, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  std::wstring result = count && text ? std::wstring(text, count) : (L"Win32 error " + std::to_wstring(error));
  if (text) LocalFree(text);
  while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n' || result.back() == L' ')) result.pop_back();
  return result;
}

std::wstring module_path(HMODULE module) {
  std::vector<wchar_t> buffer(512);
  for (;;) {
    DWORD count = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (count == 0) return {};
    if (count < buffer.size() - 1) return std::wstring(buffer.data(), count);
    if (buffer.size() >= 32768) return {};
    buffer.resize(buffer.size() * 2);
  }
}

std::wstring directory_of(const std::wstring& path) {
  size_t at = path.find_last_of(L"\\/");
  return at == std::wstring::npos ? std::wstring{} : path.substr(0, at);
}

std::wstring join_path(const std::wstring& directory, const std::wstring& leaf) {
  if (directory.empty()) return leaf;
  if (directory.back() == L'\\' || directory.back() == L'/') return directory + leaf;
  return directory + L"\\" + leaf;
}

std::wstring canonical_path(const std::wstring& path) {
  if (path.empty()) return {};
  std::vector<wchar_t> buffer(512);
  DWORD count = GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
  if (count == 0) return {};
  if (count >= buffer.size()) {
    buffer.resize(static_cast<size_t>(count) + 1);
    count = GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (count == 0 || count >= buffer.size()) return {};
  }
  std::wstring result(buffer.data(), count);
  if (result.rfind(L"\\\\?\\UNC\\", 0) == 0) result = L"\\\\" + result.substr(8);
  else if (result.rfind(L"\\\\?\\", 0) == 0) result.erase(0, 4);
  std::replace(result.begin(), result.end(), L'/', L'\\');
  return result;
}

bool path_equal(const std::wstring& left, const std::wstring& right) {
  std::wstring a = canonical_path(left);
  std::wstring b = canonical_path(right);
  return !a.empty() && !b.empty() && CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool parse_hex_digest(const std::wstring& text, std::array<unsigned char, 32>& digest) {
  if (text.size() != digest.size() * 2) return false;
  auto nibble = [](wchar_t ch) -> int {
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    if (ch >= L'a' && ch <= L'f') return ch - L'a' + 10;
    if (ch >= L'A' && ch <= L'F') return ch - L'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < digest.size(); ++i) {
    int high = nibble(text[i * 2]);
    int low = nibble(text[i * 2 + 1]);
    if (high < 0 || low < 0) return false;
    digest[i] = static_cast<unsigned char>((high << 4) | low);
  }
  return true;
}

bool same_file_identity(const FileIdentity& left, const FileIdentity& right) {
  return left.volume_serial == right.volume_serial && left.file_index == right.file_index;
}

bool same_file_content(const FileInfo& left, const FileInfo& right) {
  return left.identity.size == right.identity.size && left.sha256 == right.sha256;
}

bool open_locked_file(const std::wstring& path, LockedFile& file, std::wstring& error) {
  file.reset();
  HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    error = L"CreateFileW(" + path + L") failed: " + last_error_text();
    return false;
  }
  FileInfo info;
  if (!get_file_info(handle, info, error)) {
    CloseHandle(handle);
    return false;
  }
  file.handle_ = handle;
  file.info_ = std::move(info);
  return true;
}

bool read_pe_file(const std::wstring& path, PeInfo& info, std::wstring& error) {
  LockedFile file;
  if (!open_locked_file(path, file, error)) return false;
  LARGE_INTEGER file_size{};
  if (!GetFileSizeEx(file.handle(), &file_size) || file_size.QuadPart < sizeof(IMAGE_DOS_HEADER)) {
    error = L"PE file is too small or could not be sized";
    return false;
  }
  IMAGE_DOS_HEADER dos{};
  if (!read_at(file.handle(), LARGE_INTEGER{}, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
    error = L"Invalid DOS header in PE file: " + path;
    return false;
  }
  const LONGLONG nt_offset = dos.e_lfanew;
  if (nt_offset > file_size.QuadPart - static_cast<LONGLONG>(sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER))) {
    error = L"PE header offset is outside the file";
    return false;
  }
  LARGE_INTEGER offset{};
  offset.QuadPart = nt_offset;
  DWORD signature = 0;
  IMAGE_FILE_HEADER header{};
  if (!read_at(file.handle(), offset, &signature, sizeof(signature)) || signature != IMAGE_NT_SIGNATURE) {
    error = L"Invalid PE signature: " + path;
    return false;
  }
  offset.QuadPart += sizeof(signature);
  if (!read_at(file.handle(), offset, &header, sizeof(header))) {
    error = L"Could not read PE file header";
    return false;
  }
  info.machine = header.Machine;
  offset.QuadPart += sizeof(header);
  if (info.machine == IMAGE_FILE_MACHINE_AMD64) {
    IMAGE_OPTIONAL_HEADER64 optional{};
    if (header.SizeOfOptionalHeader < sizeof(optional) || !read_at(file.handle(), offset, &optional, sizeof(optional)) || optional.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      error = L"AMD64 PE has an invalid PE32+ optional header";
      return false;
    }
    info.optional_magic = optional.Magic;
    info.size_of_image = optional.SizeOfImage;
  } else if (info.machine == IMAGE_FILE_MACHINE_I386) {
    IMAGE_OPTIONAL_HEADER32 optional{};
    if (header.SizeOfOptionalHeader < sizeof(optional) || !read_at(file.handle(), offset, &optional, sizeof(optional)) || optional.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
      error = L"I386 PE has an invalid PE32 optional header";
      return false;
    }
    info.optional_magic = optional.Magic;
    info.size_of_image = optional.SizeOfImage;
  } else {
    error = L"Unsupported PE machine 0x" + std::to_wstring(info.machine);
    return false;
  }
  if (info.size_of_image == 0) {
    error = L"PE image has zero SizeOfImage";
    return false;
  }
  return true;
}

bool read_remote_pe(HANDLE process, uintptr_t base, PeInfo& info, std::wstring& error) {
  IMAGE_DOS_HEADER dos{};
  if (!read_exact_remote(process, base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > 0x100000) {
    error = L"Could not read a valid remote DOS header";
    return false;
  }
  uintptr_t nt = base + static_cast<uintptr_t>(dos.e_lfanew);
  if (nt < base) {
    error = L"Remote PE header address overflow";
    return false;
  }
  DWORD signature = 0;
  IMAGE_FILE_HEADER header{};
  if (!read_exact_remote(process, nt, &signature, sizeof(signature)) || signature != IMAGE_NT_SIGNATURE ||
      !read_exact_remote(process, nt + sizeof(signature), &header, sizeof(header))) {
    error = L"Could not read a valid remote PE file header";
    return false;
  }
  info.machine = header.Machine;
  uintptr_t optional = nt + sizeof(signature) + sizeof(header);
  if (info.machine == IMAGE_FILE_MACHINE_AMD64) {
    IMAGE_OPTIONAL_HEADER64 value{};
    if (header.SizeOfOptionalHeader < sizeof(value) || !read_exact_remote(process, optional, &value, sizeof(value)) || value.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
      error = L"Remote AMD64 image has an invalid PE32+ optional header";
      return false;
    }
    info.optional_magic = value.Magic;
    info.size_of_image = value.SizeOfImage;
  } else if (info.machine == IMAGE_FILE_MACHINE_I386) {
    IMAGE_OPTIONAL_HEADER32 value{};
    if (header.SizeOfOptionalHeader < sizeof(value) || !read_exact_remote(process, optional, &value, sizeof(value)) || value.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
      error = L"Remote I386 image has an invalid PE32 optional header";
      return false;
    }
    info.optional_magic = value.Magic;
    info.size_of_image = value.SizeOfImage;
  } else {
    error = L"Unsupported remote PE machine";
    return false;
  }
  if (info.size_of_image == 0 || base > std::numeric_limits<uintptr_t>::max() - info.size_of_image) {
    error = L"Remote PE image size or address range is invalid";
    return false;
  }
  return true;
}

bool inspect_remote_module(HANDLE process, HMODULE base, RemoteModule& module, std::wstring& error) {
  MODULEINFO module_info{};
  if (!GetModuleInformation(process, base, &module_info, sizeof(module_info))) {
    error = L"GetModuleInformation failed: " + last_error_text();
    return false;
  }
  std::vector<wchar_t> path(32768);
  DWORD count = GetModuleFileNameExW(process, base, path.data(), static_cast<DWORD>(path.size()));
  if (count == 0 || count >= path.size()) {
    error = L"GetModuleFileNameExW failed or truncated: " + last_error_text();
    return false;
  }
  module.base = base;
  module.size_of_image = module_info.SizeOfImage;
  module.path = canonical_path(std::wstring(path.data(), count));
  if (module.path.empty()) {
    error = L"Could not canonicalize remote module path";
    return false;
  }
  PeInfo pe;
  if (!read_remote_pe(process, reinterpret_cast<uintptr_t>(base), pe, error)) return false;
  if (pe.size_of_image != module_info.SizeOfImage || pe.machine != IMAGE_FILE_MACHINE_AMD64) {
    error = L"Remote module PE bounds/machine disagree with its mapped module information";
    return false;
  }
  LockedFile disk;
  if (!open_locked_file(module.path, disk, error)) return false;
  module.file = disk.info();
  return true;
}

bool find_remote_module(HANDLE process, const std::wstring& expected_path, RemoteModule& module, std::wstring& error) {
  DWORD needed = 0;
  std::vector<HMODULE> modules(128);
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (!EnumProcessModulesEx(process, modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed, LIST_MODULES_64BIT)) {
      error = L"EnumProcessModulesEx failed: " + last_error_text();
      return false;
    }
    if (needed <= modules.size() * sizeof(HMODULE)) break;
    size_t count = needed / sizeof(HMODULE) + 32;
    if (count > 65536) {
      error = L"Remote module list exceeds the verification limit";
      return false;
    }
    modules.resize(count);
    if (attempt == 4) {
      error = L"Remote module list kept changing during enumeration";
      return false;
    }
  }
  size_t count = std::min(modules.size(), static_cast<size_t>(needed / sizeof(HMODULE)));
  for (size_t i = 0; i < count; ++i) {
    std::vector<wchar_t> path(32768);
    DWORD length = GetModuleFileNameExW(process, modules[i], path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) continue;
    std::wstring candidate = canonical_path(std::wstring(path.data(), length));
    if (path_equal(candidate, expected_path)) return inspect_remote_module(process, modules[i], module, error);
  }
  error = L"Remote module path was not present: " + expected_path;
  return false;
}

bool is_checked_range(uintptr_t base, size_t size, uintptr_t address, size_t length) {
  if (size == 0 || length == 0 || base > std::numeric_limits<uintptr_t>::max() - size ||
      address > std::numeric_limits<uintptr_t>::max() - length) return false;
  uintptr_t end = base + size;
  uintptr_t address_end = address + length;
  return address >= base && address_end <= end;
}

}  // namespace rendererimage
