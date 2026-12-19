// SHA-256 of the launcher (it checks the downloaded compiler) against the FIPS 180-2 test vectors.
// With a file argument it prints that file's hash instead, for comparing with sha256sum.
#include <algorithm>
#include <cstdio>
#include <string>

#include "sha256.hpp"

namespace {

int failures = 0;

void expect(const std::string& message, const char* want, size_t repeat = 1) {
    launcher::Sha256 h;
    for (size_t i = 0; i < repeat; ++i) h.update(message.data(), message.size());
    const std::string got = h.hex_digest();
    if (got != want) {
        std::printf("FEHLER: %zu x \"%s\": %s statt %s\n", repeat, message.c_str(), got.c_str(), want);
        ++failures;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        std::printf("%s\n", launcher::sha256_file(argv[1]).c_str());
        return 0;
    }
    expect("", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    expect("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    expect("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    expect("a", "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", 1000000);
    // Lengths around the padding boundaries (reference: Python hashlib).
    expect(std::string(55, 'x'), "d5e285683cd4efc02d021a5c62014694958901005d6f71e89e0989fac77e4072");
    expect(std::string(56, 'x'), "04c26261370ee7541549d16dee320c723e3fd14671e66a099afe0a377c16888e");
    expect(std::string(64, 'x'), "7ce100971f64e7001e8fe5a51973ecdfe1ced42befe7ee8d5fd6219506b5393c");
    expect(std::string(119, 'q'), "c8bc8a6e9626586bb888ad131d44ed2bd37fc608e902904ade3c566c4208e6ca");
    // The same 119 bytes fed in uneven pieces.
    {
        launcher::Sha256 h;
        const std::string q(119, 'q');
        for (size_t at = 0, step = 1; at < q.size(); at += step, step = step * 3 % 17 + 1)
            h.update(q.data() + at, std::min(step, q.size() - at));
        if (h.hex_digest() != "c8bc8a6e9626586bb888ad131d44ed2bd37fc608e902904ade3c566c4208e6ca") {
            std::printf("FEHLER: Stückweise Eingabe ergibt einen anderen Hash\n");
            ++failures;
        }
    }
    std::printf(failures ? "sha256: %d Fehler\n" : "sha256: ok\n", failures);
    return failures ? 1 : 0;
}
