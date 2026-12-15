#pragma once
#include <windows.h>
#include <array>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace sher::update {
struct Version {
    std::array<unsigned,3> numbers{};
    auto operator<=>(const Version&) const=default;
};
inline constexpr Version current{{1,0,6}};
inline constexpr wchar_t current_label[]=L"1.0.6";
using Digest=std::array<unsigned char,32>;
struct Asset { std::uint64_t size{}; Digest sha{}; };
struct Release { Version version; std::wstring label; Asset setup,zip; };
enum class Status { None, Available, Current, NoManifest, Failed, Downloaded };
struct Result { Status status{Status::Failed}; Release release; std::filesystem::path path; bool portable{}; };

std::optional<Version> version(std::string_view);
std::optional<Release> verify(std::string_view text, std::string_view public_key_hex);
bool redirect_allowed(std::wstring_view from, std::wstring_view to);
Result check();
Result download(Release release, bool portable);
bool run_installer(HWND owner,const Result& result);
bool show_zip(HWND owner,const Result& result);
bool verify_package(const std::filesystem::path&,const Asset&);
}
