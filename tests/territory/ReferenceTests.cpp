#include "Fixtures.h"
#include "TestSupport.h"
#include <fstream>
#include <limits>
#include <sstream>
#include <unreal/Archive.h>
#include <unreal/ArchiveLoader.h>

namespace {
void push_u32(std::string &data, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    data.push_back(static_cast<char>((value >> shift) & 0xff));
  }
}

void push_index(std::string &data, int value) {
  unsigned magnitude =
      value < 0 ? static_cast<unsigned>(-value) : static_cast<unsigned>(value);
  unsigned first = (magnitude & 63U) | (value < 0 ? 128U : 0U);
  magnitude >>= 6;
  data.push_back(static_cast<char>(first | (magnitude ? 64U : 0U)));
  while (magnitude) {
    unsigned next = magnitude & 127U;
    magnitude >>= 7;
    data.push_back(static_cast<char>(next | (magnitude ? 128U : 0U)));
  }
}

std::string make_forward_export_archive_bytes() {
  std::string names;
  for (const std::string name : {"None", "Pawn", "Actor"}) {
    push_index(names, static_cast<int>(name.size() + 1));
    names += name;
    names += '\0';
    push_u32(names, 0);
  }
  std::string exports;
  // Export 1 ("Pawn") references Export 2 ("Actor") as both class and super.
  push_index(exports, 2);
  push_index(exports, 2);
  push_u32(exports, 0);
  push_index(exports, 1);
  push_u32(exports, 0);
  push_index(exports, 0);
  // Export 2 ("Actor") has no class or super.
  push_index(exports, 0);
  push_index(exports, 0);
  push_u32(exports, 0);
  push_index(exports, 2);
  push_u32(exports, 0);
  push_index(exports, 0);

  std::string bytes;
  push_u32(bytes, 0x9e2a83c1);
  push_u32(bytes, 100);
  push_u32(bytes, 0);
  push_u32(bytes, 3);
  push_u32(bytes, 64);
  push_u32(bytes, 2);
  push_u32(bytes, static_cast<std::uint32_t>(64 + names.size()));
  push_u32(bytes, 0);
  push_u32(bytes, static_cast<std::uint32_t>(64 + names.size() + exports.size()));
  bytes.resize(64, '\0');
  return bytes + names + exports;
}
} // namespace

int reference_tests() {
  using namespace territory;
  int failures = 0;
  auto refs = make_reference_fixture();
  failures += expect(refs.a.reference().object_path == "GroupA.Same",
                     "retain outer path A");
  failures += expect(refs.b.reference().object_path == "GroupB.Same",
                     "retain outer path B");
  failures +=
      expect(refs.a.reference().package == "Shared", "retain imported package");
  failures += expect(refs.a.reference().class_name == "Shader",
                     "retain true material class");
  auto a = refs.a.untyped(), b = refs.b.untyped();
  failures +=
      expect(a && b && a != b, "equal leaves in different groups do not alias");
  failures += expect(a && a->asset_reference().object_path == "GroupA.Same",
                     "resolved object retains identity");
  failures += expect(a && a->serial_begin() == 512 && a->serial_end() == 513,
                     "export serial bounds are exact");
  failures +=
      expect(!refs.shader.as<unreal::Texture>(), "shader is not a bitmap");
  failures += expect(bool(refs.shader.as<unreal::Material>()),
                     "narrow lookup does not poison material");
  failures += expect(!refs.empty.has_reference() && !refs.empty.untyped(),
                     "null differs from missing reference");
  failures += expect(refs.missing.has_reference() && !refs.missing.untyped(),
                     "absent import retains identity");
  failures += expect(!refs.wrong_group.untyped(),
                     "absent group cannot use same leaf in another group");
  {
    TestDirectory directory;
    auto fixture = make_texture_fixture(directory.path());
    auto &target = *fixture->archive;
    target.export_map[0].object_name = fixture->names.name("g_01");
    target.export_map.push_back({fixture->names.name("Package"),
                                 {},
                                 0,
                                 fixture->names.name("Texture"),
                                 0,
                                 {},
                                 {},
                                 {}});
    target.export_map[0].package_index = 3;
    const auto exact = target.object_loader.load_object(
        {"Fixture", "Texture.g_01", "Texture"});
    failures += expect(bool(std::dynamic_pointer_cast<unreal::Texture>(exact)),
                       "lowercase texture export is a readable bitmap");
    failures += expect(target.object_loader.load_object(
                           {"Fixture", "Texture.G_01", "Texture"}) == exact,
                       "G_01 import resolves lowercase g_01 export");
    failures += expect(target.object_loader.load_object(
                           {"fIXTURE", "tEXTURE.g_01", "tEXTURE"}) == exact,
                       "reference package group and class ignore ASCII case");
    failures +=
        expect(exact && exact->asset_reference().object_path == "Texture.g_01",
               "case-insensitive lookup preserves serialized export spelling");
    failures += expect(
        !target.object_loader.load_object({"Fixture", "Other.G_01", "Texture"}),
        "case-insensitive lookup does not ignore the group");
    failures += expect(
        !target.object_loader.load_object({"Other", "Texture.G_01", "Texture"}),
        "case-insensitive lookup does not ignore the package");
    failures += expect(!target.object_loader.load_object(
                           {"Fixture", "Texture.G_01", "Shader"}),
                       "case-insensitive lookup does not ignore the class");
    failures +=
        expect(!target.object_loader.load_object(
                   {"Fixture", "Texture.G_01_extra", "Texture"}),
               "case-insensitive lookup requires the complete object name");
  }
  auto &archive = *refs.archive;
  archive.import_map[1].package_index = -2;
  failures +=
      expect(throws([&] { (void)archive.object_reference(unreal::Index{-4}); }),
             "reject cyclic outer chain");
  archive.import_map[1].package_index = 999;
  failures +=
      expect(throws([&] { (void)archive.object_reference(unreal::Index{-4}); }),
             "reject invalid outer chain");
  // Check extreme indices via reference metadata, before the unsafe old loader.
  failures += expect(throws([&] {
                       (void)archive.object_reference(
                           unreal::Index{std::numeric_limits<int>::min()});
                     }),
                     "reject minimum signed index without overflow");
  {
    TestDirectory directory;
    const auto bytes = make_forward_export_archive_bytes();
    // Place a directory with the package name in an earlier search dir and a
    // dangling symlink (when the OS allows symlink creation) in another to
    // ensure only regular files match.
    std::filesystem::create_directories(directory.path() / "first" /
                                        "forwardtest.utx");
    std::filesystem::create_directories(directory.path() / "second");
    std::error_code symlink_ec;
    std::filesystem::create_symlink(directory.path() / "missing.utx",
                                    directory.path() / "second" /
                                        "forwardtest.utx",
                                    symlink_ec);
    std::filesystem::create_directories(directory.path() / "textures");
    {
      std::ofstream out(directory.path() / "textures" / "forwardtest.utx",
                        std::ios::binary);
      for (const char c : std::string("Lineage2Ver111")) {
        out.put(c);
        out.put('\0');
      }
      for (const unsigned char c : bytes) {
        out.put(static_cast<char>(c ^ 0xac));
      }
    }
    int reads = 0;
    unreal::ArchiveLoader loader(
        directory.path(),
        {unreal::SearchConfig{"First", "utx"},
         unreal::SearchConfig{"Second", "utx"},
         unreal::SearchConfig{"Textures", "utx"}},
        [&](const std::filesystem::path &, unreal::ArchiveReadPhase phase) {
          if (phase == unreal::ArchiveReadPhase::Before) {
            ++reads;
          }
        });
    auto *loaded = loader.load_archive("ForwardTest");
    auto *cached = loader.load_archive("forwardtest");
    failures += expect(loaded != nullptr,
                       "ArchiveLoader skips non-file matches and resolves package case-insensitively");
    failures += expect(cached == loaded && reads == 1,
                       "ArchiveLoader caches loaded packages case-insensitively");
    failures += expect(loaded && loaded->export_map.size() == 2 &&
                           loaded->export_map[0].class_name == "Actor" &&
                           loaded->export_map[0].super_name == "Actor",
                       "Archive resolves forward export_map class and super references");

    struct CurrentPathGuard {
      std::filesystem::path previous = std::filesystem::current_path();
      ~CurrentPathGuard() { std::filesystem::current_path(previous); }
    } cwd_guard;
    std::filesystem::current_path(directory.path() / "textures");
    unreal::ArchiveLoader cwd_loader({}, {unreal::SearchConfig{"", "utx"}});
    failures += expect(cwd_loader.load_archive("ForwardTest") != nullptr,
                       "ArchiveLoader loads from current directory when root and search dir are empty");
  }
  return failures;
}
