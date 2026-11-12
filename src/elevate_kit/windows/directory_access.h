#pragma once

#include <windows.h>

#include <optional>
#include <string>

namespace elevate_kit {
namespace internal {

// Returns whether the token can modify the directory, or nullopt on failure.
std::optional<bool> DirectoryWritable(PSECURITY_DESCRIPTOR descriptor,
                                      HANDLE impersonation_token);
bool DirectoryIsProtected(const std::wstring &directory);

}  // namespace internal
}  // namespace elevate_kit
