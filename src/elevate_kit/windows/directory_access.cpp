#include "directory_access.h"

#include "../logger.h"

#include <aclapi.h>
#include <nonstd/scope.hpp>

#include <string>
#include <vector>

namespace elevate_kit {
namespace internal {
namespace {

bool Failed(const char *stage, DWORD error) {
    LogError("directory protection: {} failed, error={}", stage, error);
    return false;
}

}  // namespace

std::optional<bool> DirectoryWritable(PSECURITY_DESCRIPTOR descriptor,
                                      HANDLE impersonation_token) {
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted)) {
        Failed("GetSecurityDescriptorDacl", GetLastError());
        return std::nullopt;
    }
    if (present && dacl) {
        for (DWORD index = 0; index < dacl->AceCount; ++index) {
            void *ace = nullptr;
            if (!GetAce(dacl, index, &ace)) {
                Failed("GetAce", GetLastError());
                return std::nullopt;
            }
            auto type = static_cast<ACE_HEADER *>(ace)->AceType;
            if (type >= ACCESS_ALLOWED_CALLBACK_ACE_TYPE &&
                type <= SYSTEM_ALARM_CALLBACK_OBJECT_ACE_TYPE) {
                Failed("unsupported callback or conditional ACE",
                       ERROR_NOT_SUPPORTED);
                return std::nullopt;
            }
        }
    }

    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE,
                            FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    DWORD privilege_size = sizeof(PRIVILEGE_SET);
    std::vector<unsigned char> privileges(privilege_size);
    DWORD granted = 0;
    BOOL access = FALSE;
    if (!AccessCheck(descriptor, impersonation_token, MAXIMUM_ALLOWED, &mapping,
                     reinterpret_cast<PRIVILEGE_SET *>(privileges.data()),
                     &privilege_size, &granted, &access)) {
        DWORD error = GetLastError();
        if (error != ERROR_INSUFFICIENT_BUFFER) {
            Failed("AccessCheck", error);
            return std::nullopt;
        }
        privileges.resize(privilege_size);
        if (!AccessCheck(descriptor, impersonation_token, MAXIMUM_ALLOWED,
                         &mapping,
                         reinterpret_cast<PRIVILEGE_SET *>(privileges.data()),
                         &privilege_size, &granted, &access)) {
            Failed("AccessCheck", GetLastError());
            return std::nullopt;
        }
    }
    constexpr DWORD kWriteRights = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY |
                                   FILE_DELETE_CHILD | FILE_WRITE_ATTRIBUTES |
                                   FILE_WRITE_EA | DELETE | WRITE_DAC |
                                   WRITE_OWNER;
    return access != FALSE && (granted & kWriteRights) != 0;
}

bool DirectoryIsProtected(const std::wstring &directory) {
    HANDLE raw_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE,
                          &raw_token)) {
        return Failed("OpenProcessToken", GetLastError());
    }
    auto token = nonstd::make_unique_resource_checked(raw_token, nullptr,
                                                      CloseHandle);
    TOKEN_ELEVATION_TYPE type{};
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenElevationType, &type,
                             sizeof(type), &size)) {
        return Failed("TokenElevationType", GetLastError());
    }
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation,
                             sizeof(elevation), &size)) {
        return Failed("TokenElevation", GetLastError());
    }
    HANDLE linked_raw = nullptr;
    if (type == TokenElevationTypeFull) {
        TOKEN_LINKED_TOKEN linked{};
        if (!GetTokenInformation(token.get(), TokenLinkedToken, &linked,
                                 sizeof(linked), &size)) {
            return Failed("TokenLinkedToken", GetLastError());
        }
        linked_raw = linked.LinkedToken;
    } else if (elevation.TokenIsElevated) {
        return Failed("unavailable unelevated token", ERROR_NO_TOKEN);
    }
    auto linked = nonstd::make_unique_resource_checked(linked_raw, nullptr,
                                                       CloseHandle);
    if (linked_raw) {
        TOKEN_ELEVATION linked_elevation{};
        if (!GetTokenInformation(linked_raw, TokenElevation, &linked_elevation,
                                 sizeof(linked_elevation), &size)) {
            return Failed("linked TokenElevation", GetLastError());
        }
        if (linked_elevation.TokenIsElevated) {
            return Failed("linked token is elevated", ERROR_NO_TOKEN);
        }
    }
    HANDLE impersonation_raw = nullptr;
    if (!DuplicateToken(linked_raw ? linked_raw : token.get(),
                        SecurityIdentification, &impersonation_raw)) {
        return Failed("DuplicateToken", GetLastError());
    }
    auto impersonation = nonstd::make_unique_resource_checked(
            impersonation_raw, nullptr, CloseHandle);
    HANDLE directory_raw = CreateFileW(
            directory.c_str(), READ_CONTROL,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (directory_raw == INVALID_HANDLE_VALUE) {
        return Failed("open directory", GetLastError());
    }
    auto directory_handle = nonstd::make_unique_resource_checked(
            directory_raw, INVALID_HANDLE_VALUE, CloseHandle);
    PSECURITY_DESCRIPTOR descriptor_raw = nullptr;
    DWORD error = GetSecurityInfo(
            directory_handle.get(), SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION |
                    DACL_SECURITY_INFORMATION,
            nullptr, nullptr, nullptr, nullptr, &descriptor_raw);
    if (error != ERROR_SUCCESS) {
        return Failed("GetSecurityInfo", error);
    }
    auto descriptor = nonstd::make_unique_resource_checked(descriptor_raw,
                                                           nullptr, LocalFree);
    auto writable = DirectoryWritable(descriptor.get(), impersonation.get());
    return writable && !*writable;
}

}  // namespace internal
}  // namespace elevate_kit
