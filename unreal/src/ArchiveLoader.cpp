#include "pch.h"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <unreal/Archive.h>
#include <unreal/ArchiveLoader.h>

#include "Decryptor.h"

namespace unreal {
namespace {

template <typename CharT>
constexpr auto fold_ascii_char(CharT c) -> CharT {
  if (c >= static_cast<CharT>('A') && c <= static_cast<CharT>('Z')) {
    return static_cast<CharT>(c - static_cast<CharT>('A') +
                              static_cast<CharT>('a'));
  }
  return c;
}

auto fold_ascii(std::string value) -> std::string {
  for (auto &c : value) {
    c = fold_ascii_char(c);
  }
  return value;
}

auto equals_ascii_case_insensitive(
    const std::filesystem::path::string_type &lhs,
    const std::filesystem::path::string_type &rhs) -> bool {
  if (lhs.size() != rhs.size()) {
    return false;
  }
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    if (fold_ascii_char(lhs[i]) != fold_ascii_char(rhs[i])) {
      return false;
    }
  }
  return true;
}

enum class ChildKind { Directory, RegularFile };

auto matches_kind(const std::filesystem::path &path, ChildKind kind) -> bool {
  std::error_code ec;
  if (kind == ChildKind::Directory) {
    return std::filesystem::is_directory(path, ec) && !ec;
  }
  return std::filesystem::is_regular_file(path, ec) && !ec;
}

auto resolve_child_case_insensitive(const std::filesystem::path &root,
                                    const std::string &name, ChildKind kind)
    -> std::optional<std::filesystem::path> {
  const auto search_root =
      root.empty() ? std::filesystem::path(".") : root;
  std::error_code ec;
  std::filesystem::directory_iterator it(search_root, ec);
  if (ec) {
    const auto exact = root.empty() ? std::filesystem::path(name) : (root / name);
    if (matches_kind(exact, kind)) {
      return exact;
    }
    return std::nullopt;
  }

  const auto target = std::filesystem::path(name).native();
  std::filesystem::path match;
  for (const auto end = std::filesystem::directory_iterator{}; it != end;
       it.increment(ec)) {
    if (ec) {
      break;
    }
    const auto &entry_path = it->path();
    if (!equals_ascii_case_insensitive(entry_path.filename().native(),
                                       target)) {
      continue;
    }
    if (!matches_kind(entry_path, kind)) {
      continue;
    }
    if (!match.empty()) {
      throw std::runtime_error("Ambiguous package path: " + name);
    }
    match = entry_path;
  }

  if (ec && match.empty()) {
    const auto exact = root.empty() ? std::filesystem::path(name) : (root / name);
    if (matches_kind(exact, kind)) {
      return exact;
    }
    return std::nullopt;
  }

  if (match.empty()) {
    return std::nullopt;
  }

  return match;
}

auto resolve_path_case_insensitive(const std::filesystem::path &root,
                                   const std::filesystem::path &relative)
    -> std::optional<std::filesystem::path> {
  auto current = relative.is_absolute()
                     ? relative.root_path()
                     : (root.empty() ? std::filesystem::path(".") : root);
  const auto rel = relative.is_absolute() ? relative.relative_path() : relative;
  for (const auto &part : rel) {
    if (part.empty() || part == ".") {
      continue;
    }
    if (part == "..") {
      current /= part;
      continue;
    }
    auto resolved = resolve_child_case_insensitive(current, part.string(),
                                                   ChildKind::Directory);
    if (!resolved) {
      return std::nullopt;
    }
    current = std::move(*resolved);
  }
  return current;
}

} // namespace

auto ArchiveLoader::load_archive(const std::string &name) const -> Archive * {
  const auto cache_key = fold_ascii(name);
  const auto pair = m_archives.find(cache_key);

  if (pair != m_archives.end()) {
    return &pair->second;
  }

  utils::Log(utils::LOG_INFO, "Unreal")
      << "Loading package: " << name << std::endl;

  for (const auto &config : m_configs) {
    const auto dir =
        resolve_path_case_insensitive(m_root_path, config.directory);
    if (!dir) {
      continue;
    }

    const auto path = resolve_child_case_insensitive(
        *dir, name + "." + config.extension, ChildKind::RegularFile);
    if (!path) {
      continue;
    }

    return load_and_cache_archive(name, *path);
  }

  utils::Log(utils::LOG_WARN, "Unreal")
      << "Can't find package: " << name << std::endl;

  return nullptr;
}

auto ArchiveLoader::load_and_cache_archive(
    const std::string &name, const std::filesystem::path &path) const
    -> Archive * {

  std::stringstream decrypted;
  const Decryptor decryptor;
  if (m_observer) m_observer(path, ArchiveReadPhase::Before);
  decryptor.decrypt(path, decrypted);
  if (m_observer) m_observer(path, ArchiveReadPhase::After);

  const auto inserted = m_archives.try_emplace(fold_ascii(name), name,
                                               std::move(decrypted), *this);
  auto *archive = &inserted.first->second;

  utils::Log(utils::LOG_INFO, "Unreal")
      << "Package loaded: " << name
      << " (file: " << archive->header.file_version
      << ", license: " << archive->header.license_version << ")" << std::endl;

  return archive;
}
} // namespace unreal
