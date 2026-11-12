#ifdef _WIN32

#include "elevate_kit/windows/directory_access.h"

#include <sddl.h>
#include <shlobj.h>

#include <nonstd/scope.hpp>
#include "doctest/doctest.h"

#include <string>
#include <vector>

TEST_CASE("directory effective write access") {
    HANDLE process_token = nullptr;
    REQUIRE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE,
                             &process_token));
    HANDLE token = nullptr;
    BOOL duplicated =
            DuplicateToken(process_token, SecurityImpersonation, &token);
    CloseHandle(process_token);
    REQUIRE(duplicated);
    auto token_guard =
            nonstd::make_unique_resource_checked(token, nullptr, CloseHandle);

    auto check = [token](const std::wstring &sddl) {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
            return std::optional<bool>();
        }
        auto result =
                elevate_kit::internal::DirectoryWritable(descriptor, token);
        LocalFree(descriptor);
        return result;
    };

    SUBCASE("read only") {
        auto result = check(L"O:SYG:SYD:(A;;FR;;;WD)");
        REQUIRE(result.has_value());
        CHECK_FALSE(*result);
    }
    SUBCASE("add file") {
        auto result = check(L"O:SYG:SYD:(A;;0x2;;;WD)");
        REQUIRE(result.has_value());
        CHECK(*result);
    }
    SUBCASE("deny before allow") {
        auto result = check(L"O:SYG:SYD:(D;;0x2;;;WD)(A;;0x2;;;WD)");
        REQUIRE(result.has_value());
        CHECK_FALSE(*result);
    }
    SUBCASE("null DACL") {
        auto result = check(L"O:SYG:SYD:NO_ACCESS_CONTROL");
        REQUIRE(result.has_value());
        CHECK(*result);
    }
    SUBCASE("owner has implicit write DACL") {
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        REQUIRE(size > 0);
        std::vector<unsigned char> buffer(size);
        REQUIRE(GetTokenInformation(token, TokenUser, buffer.data(), size,
                                    &size));
        auto user = reinterpret_cast<TOKEN_USER *>(buffer.data());
        LPWSTR sid = nullptr;
        REQUIRE(ConvertSidToStringSidW(user->User.Sid, &sid));
        std::wstring sddl = std::wstring(L"O:") + sid + L"G:SYD:";
        LocalFree(sid);
        auto result = check(sddl);
        REQUIRE(result.has_value());
        CHECK(*result);
    }
    SUBCASE("invalid token fails closed") {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:SYG:SYD:(A;;FR;;;WD)", SDDL_REVISION_1, &descriptor,
                nullptr));
        auto result =
                elevate_kit::internal::DirectoryWritable(descriptor, nullptr);
        LocalFree(descriptor);
        CHECK_FALSE(result.has_value());
    }
    SUBCASE("conditional ACE fails closed") {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:SYG:SYD:(XA;;0x2;;;WD;(@User.Title == \"Test\"))",
                SDDL_REVISION_1, &descriptor, nullptr));
        auto descriptor_guard = nonstd::make_unique_resource_checked(
                descriptor, nullptr, LocalFree);
        BOOL present = FALSE;
        BOOL defaulted = FALSE;
        PACL dacl = nullptr;
        REQUIRE(GetSecurityDescriptorDacl(descriptor, &present, &dacl,
                                          &defaulted));
        REQUIRE(present);
        REQUIRE(dacl);
        void *ace = nullptr;
        REQUIRE(GetAce(dacl, 0, &ace));
        REQUIRE(static_cast<ACE_HEADER *>(ace)->AceType ==
                ACCESS_ALLOWED_CALLBACK_ACE_TYPE);
        CHECK_FALSE(elevate_kit::internal::DirectoryWritable(descriptor, token)
                            .has_value());
    }
}

TEST_CASE("directory protection checks actual Windows directories") {
    auto check_known_folder = [](REFKNOWNFOLDERID id, const char *name) {
        INFO(name);
        PWSTR raw = nullptr;
        HRESULT result =
                SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
        if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
            result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
            return;
        }
        INFO("SHGetKnownFolderPath HRESULT: ",
             static_cast<unsigned long>(result));
        REQUIRE(SUCCEEDED(result));
        REQUIRE(raw);
        auto path = nonstd::make_unique_resource_checked(raw, nullptr,
                                                         CoTaskMemFree);
        DWORD attributes = GetFileAttributesW(path.get());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND ||
                error == ERROR_PATH_NOT_FOUND) {
                return;
            }
            INFO("GetFileAttributesW error: ", error);
            FAIL("known folder attributes query failed");
        }
        REQUIRE((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
        CHECK(elevate_kit::internal::DirectoryIsProtected(path.get()));
    };
    check_known_folder(FOLDERID_ProgramFiles, "ProgramFiles");
    check_known_folder(FOLDERID_ProgramFilesX86, "ProgramFilesX86");

    std::vector<wchar_t> system_path(32768);
    UINT system_size = GetSystemDirectoryW(
            system_path.data(), static_cast<UINT>(system_path.size()));
    INFO("GetSystemDirectoryW error: ", GetLastError());
    REQUIRE(system_size > 0);
    REQUIRE(system_size < system_path.size());
    CHECK(elevate_kit::internal::DirectoryIsProtected(system_path.data()));

    std::vector<wchar_t> temp_path(32768);
    DWORD temp_size = GetTempPathW(static_cast<DWORD>(temp_path.size()),
                                   temp_path.data());
    INFO("GetTempPathW error: ", GetLastError());
    REQUIRE(temp_size > 0);
    REQUIRE(temp_size < temp_path.size());
    CHECK_FALSE(elevate_kit::internal::DirectoryIsProtected(temp_path.data()));

    GUID guid{};
    REQUIRE(SUCCEEDED(CoCreateGuid(&guid)));
    wchar_t guid_text[39]{};
    REQUIRE(StringFromGUID2(guid, guid_text, 39) != 0);
    std::wstring missing = std::wstring(temp_path.data()) + guid_text;
    REQUIRE(GetFileAttributesW(missing.c_str()) == INVALID_FILE_ATTRIBUTES);
    DWORD missing_error = GetLastError();
    REQUIRE((missing_error == ERROR_FILE_NOT_FOUND ||
             missing_error == ERROR_PATH_NOT_FOUND));
    CHECK_FALSE(elevate_kit::internal::DirectoryIsProtected(missing));
}

#endif
