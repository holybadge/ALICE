#include "tagger/core/uuid.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace {

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireThrows(Function&& function) {
  try {
    function();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

}  // namespace

int main() {
  try {
    using namespace tagger::core;
    constexpr std::array<std::uint8_t, 10> random = {
        0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0, 0x11, 0x22};
    const std::string uuid = uuidV7FromParts(0x0123456789abULL, random);
    require(uuid == "01234567-89ab-7234-9678-9abcdef01122",
            "deterministic UUIDv7 encoding is incorrect");
    require(isCanonicalUuid(uuid) && isUuidV7(uuid),
            "generated UUIDv7 did not validate");
    require(formatUuid(parseUuid(uuid)) == uuid, "UUID round trip failed");
    require(!isCanonicalUuid("01234567-89AB-7234-9678-9abcdef01122"),
            "uppercase UUID was accepted as canonical");
    require(!isUuidV7("01234567-89ab-6234-9678-9abcdef01122"),
            "non-v7 UUID was accepted");
    require(!isUuidV7("01234567-89ab-7234-7678-9abcdef01122"),
            "non-RFC variant was accepted");
    requireThrows([&] { requireUuidV7("bad", "test UUID"); });
    requireThrows([&] {
      static_cast<void>(uuidV7FromParts(std::uint64_t{1} << 48, random));
    });

    std::unordered_set<std::string> generated;
    for (int index = 0; index < 1000; ++index) {
      const std::string value = generateUuidV7();
      require(isUuidV7(value), "runtime-generated UUIDv7 is invalid");
      require(generated.insert(value).second,
              "runtime UUIDv7 generator produced a duplicate");
    }
    std::cout << "uuid_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "uuid_test failed: " << error.what() << '\n';
    return 1;
  }
}
