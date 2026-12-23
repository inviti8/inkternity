#include "AppKeyBackup.hpp"

#ifndef __EMSCRIPTEN__

#include "crypto/stellar/Stellar.hpp"

#include <nlohmann/json.hpp>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace AppKeyBackup {
namespace {

// The contract's defaults. A blob asking for less than these is refused.
constexpr uint32_t kMemoryKiB = 19456, kIterations = 2, kParallelism = 1;
// Upper bounds, so a hostile blob cannot make the app allocate gigabytes.
constexpr uint32_t kMaxMemoryKiB = 1024 * 1024, kMaxIterations = 16, kMaxParallelism = 8;

using ojson = nlohmann::ordered_json;   // the field order is part of the format's look; keep it

const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string b64_encode(const uint8_t* d, size_t n, bool url) {
    std::string out;
    for (size_t i = 0; i < n; i += 3) {
        const unsigned b0 = d[i], b1 = i + 1 < n ? d[i + 1] : 0, b2 = i + 2 < n ? d[i + 2] : 0;
        out.push_back(kB64[b0 >> 2]);
        out.push_back(kB64[((b0 & 3) << 4) | (b1 >> 4)]);
        out.push_back(i + 1 < n ? kB64[((b1 & 15) << 2) | (b2 >> 6)] : '=');
        out.push_back(i + 2 < n ? kB64[b2 & 63] : '=');
    }
    if (url) {
        for (char& c : out) { if (c == '+') c = '-'; else if (c == '/') c = '_'; }
        while (!out.empty() && out.back() == '=') out.pop_back();
    }
    return out;
}
std::string b64_encode(const std::vector<uint8_t>& v) { return b64_encode(v.data(), v.size(), false); }

// Standard or URL alphabet, padding optional. False on any other character.
bool b64_decode(const std::string& s, std::vector<uint8_t>& out) {
    out.clear();
    unsigned acc = 0;
    int bits = 0;
    for (char c : s) {
        if (c == '=') break;
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else return false;
        acc = (acc << 6) | static_cast<unsigned>(v);
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF)); }
    }
    return true;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool aes_gcm(bool encrypt, const uint8_t key[32], const std::vector<uint8_t>& nonce,
             const std::vector<uint8_t>& in, std::vector<uint8_t>& out, std::vector<uint8_t>& tag) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    bool ok = false;
    out.assign(in.size() + 16, 0);
    int len = 0, total = 0;
    do {
        if (EVP_CipherInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr, encrypt ? 1 : 0) != 1) break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) != 1) break;
        if (EVP_CipherInit_ex(ctx, nullptr, nullptr, key, nonce.data(), encrypt ? 1 : 0) != 1) break;
        if (EVP_CipherUpdate(ctx, out.data(), &len, in.data(), static_cast<int>(in.size())) != 1) break;
        total = len;
        if (!encrypt) {
            if (tag.size() != 16) break;
            if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag.data()) != 1) break;
        }
        if (EVP_CipherFinal_ex(ctx, out.data() + total, &len) != 1) break;   // fails here on a wrong code
        total += len;
        if (encrypt) {
            tag.assign(16, 0);
            if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag.data()) != 1) break;
        }
        ok = true;
    } while (false);
    EVP_CIPHER_CTX_free(ctx);
    if (ok) out.resize(static_cast<size_t>(total)); else out.clear();
    return ok;
}

std::string to_hex(const uint8_t* d, size_t n) {
    static const char* H = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) { s.push_back(H[d[i] >> 4]); s.push_back(H[d[i] & 15]); }
    return s;
}

}  // namespace

std::string normalise_code(const std::string& typed) {
    std::string out;
    for (char c : typed) {
        if (c == '-' || std::isspace(static_cast<unsigned char>(c))) continue;
        char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        // The phone never shows I, L or O (Crockford base32), so these can only
        // be misreadings of 1 and 0. Forgive them.
        if (u == 'I' || u == 'L') u = '1';
        else if (u == 'O') u = '0';
        out.push_back(u);
    }
    return out;
}

bool code_is_well_formed(const std::string& typed) {
    const std::string c = normalise_code(typed);
    if (c.size() != 12) return false;
    static const std::string alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    return std::all_of(c.begin(), c.end(), [](char ch) { return alphabet.find(ch) != std::string::npos; });
}

bool derive_key(const std::string& code, const std::vector<uint8_t>& salt,
                uint32_t memoryKiB, uint32_t iterations, uint32_t parallelism, uint8_t out[32]) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr);
    if (!kdf) return false;
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (!ctx) return false;
    uint32_t threads = 1, lanes = parallelism, mem = memoryKiB, iters = iterations, version = 0x13;
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, const_cast<char*>(code.data()), code.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<uint8_t*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &iters),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_THREADS, &threads),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &lanes),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &mem),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_VERSION, &version),
        OSSL_PARAM_construct_end()};
    const bool ok = EVP_KDF_derive(ctx, out, 32, params) == 1;
    EVP_KDF_CTX_free(ctx);
    return ok;
}

bool secret_matches_pub(const std::string& secretIn, const std::string& pub) {
    const std::string secret = trim(secretIn);
    Stellar::Seed seed{};
    bool have = false;
    if (secret.size() == 56 && secret[0] == 'S' && secret.find(' ') == std::string::npos) {
        have = Stellar::decode_seed(secret, seed);
    } else if (Stellar::mnemonic_valid(secret)) {
        Stellar::Bip39Seed master{};
        if (Stellar::mnemonic_to_seed(secret, "", master)) {
            Stellar::sep0005_derive(master, /*account=*/0, seed);
            have = true;
        }
        std::fill(master.begin(), master.end(), uint8_t{0});
    }
    if (!have) return false;
    Stellar::PubKey pk{};
    Stellar::seed_to_pubkey(seed, pk);
    std::fill(seed.begin(), seed.end(), uint8_t{0});
    return Stellar::encode_pubkey(pk) == pub;
}

std::string seal_with(const std::string& plaintext, const std::string& code,
                      const std::vector<uint8_t>& salt, const std::vector<uint8_t>& nonce, std::string& error) {
    uint8_t key[32];
    if (!derive_key(normalise_code(code), salt, kMemoryKiB, kIterations, kParallelism, key)) {
        error = "Could not prepare the backup (key derivation is not available).";
        return {};
    }
    std::vector<uint8_t> ct, tag;
    const std::vector<uint8_t> in(plaintext.begin(), plaintext.end());
    const bool ok = aes_gcm(true, key, nonce, in, ct, tag);
    OPENSSL_cleanse(key, sizeof key);
    if (!ok) { error = "Could not encrypt the backup."; return {}; }
    ojson blob;
    blob["v"] = 1;
    blob["kdf"] = ojson{{"name", "argon2id"}, {"memoryKiB", kMemoryKiB}, {"iterations", kIterations},
                        {"parallelism", kParallelism}, {"salt", b64_encode(salt)}};
    blob["cipher"] = "AES-256-GCM";
    blob["nonce"] = b64_encode(nonce);
    blob["ct"] = b64_encode(ct);
    blob["mac"] = b64_encode(tag);
    return blob.dump();
}

std::string seal_backup(const Payload& p, const std::string& code, std::string& error, std::string* blobOut) {
    if (!code_is_well_formed(code)) { error = "That code is not complete. It is 12 letters and digits."; return {}; }
    if (!secret_matches_pub(p.secret, p.pub)) { error = "This app's key could not be read."; return {}; }
    std::vector<uint8_t> salt(16), nonce(12);
    if (RAND_bytes(salt.data(), 16) != 1 || RAND_bytes(nonce.data(), 12) != 1) { error = "Could not prepare the backup."; return {}; }
    ojson plain;
    plain["t"] = "hvym-app-key";
    plain["v"] = 1;
    plain["app"] = "inkternity";
    plain["pub"] = p.pub;
    plain["secret"] = trim(p.secret);
    const std::string blob = seal_with(plain.dump(), code, salt, nonce, error);
    if (blob.empty()) return {};
    if (blobOut) *blobOut = blob;
    return "hvym:appkey?d=" + b64_encode(reinterpret_cast<const uint8_t*>(blob.data()), blob.size(), true);
}

bool open_backup(const std::string& pasted, const std::string& code, Payload& out, std::string& error) {
    if (!code_is_well_formed(code)) { error = "That code is not complete. It is 12 letters and digits."; return false; }
    std::string text = trim(pasted);
    // Tolerate the QR form too, and stray text around the JSON (an email signature).
    if (text.rfind("hvym:appkey?d=", 0) == 0) {
        std::vector<uint8_t> raw;
        if (!b64_decode(text.substr(14), raw)) { error = "That is not a HEAVYMETA app backup."; return false; }
        text.assign(raw.begin(), raw.end());
    } else {
        const size_t a = text.find('{'), b = text.rfind('}');
        if (a == std::string::npos || b == std::string::npos || b < a) { error = "That is not a HEAVYMETA app backup."; return false; }
        text = text.substr(a, b - a + 1);
    }
    std::vector<uint8_t> salt, nonce, ct, tag;
    uint32_t mem = 0, iters = 0, par = 0;
    try {
        const nlohmann::json j = nlohmann::json::parse(text);
        if (j.at("v").get<int>() != 1) { error = "This backup is from a newer HEAVYMETA app. Update Inkternity."; return false; }
        const auto& k = j.at("kdf");
        if (k.at("name").get<std::string>() != "argon2id" || j.at("cipher").get<std::string>() != "AES-256-GCM") {
            error = "This backup uses a format Inkternity does not know."; return false;
        }
        mem = k.at("memoryKiB").get<uint32_t>();
        iters = k.at("iterations").get<uint32_t>();
        par = k.at("parallelism").get<uint32_t>();
        if (!b64_decode(k.at("salt").get<std::string>(), salt) || !b64_decode(j.at("nonce").get<std::string>(), nonce) ||
            !b64_decode(j.at("ct").get<std::string>(), ct) || !b64_decode(j.at("mac").get<std::string>(), tag)) {
            error = "That is not a HEAVYMETA app backup."; return false;
        }
    } catch (...) {
        error = "That is not a HEAVYMETA app backup. Paste the whole text the phone shared.";
        return false;
    }
    if (mem < kMemoryKiB || iters < kIterations || par < kParallelism) { error = "This backup is protected too weakly to accept."; return false; }
    if (mem > kMaxMemoryKiB || iters > kMaxIterations || par > kMaxParallelism || salt.size() < 8 || nonce.size() != 12 || tag.size() != 16) {
        error = "That is not a HEAVYMETA app backup."; return false;
    }
    uint8_t key[32];
    if (!derive_key(normalise_code(code), salt, mem, iters, par, key)) { error = "Could not open the backup (key derivation is not available)."; return false; }
    std::vector<uint8_t> plain;
    const bool ok = aes_gcm(false, key, nonce, ct, plain, tag);
    OPENSSL_cleanse(key, sizeof key);
    if (!ok) { error = "The code does not match this backup. Check the code on the phone and try again."; return false; }
    bool good = false;
    try {
        const nlohmann::json p = nlohmann::json::parse(std::string(plain.begin(), plain.end()));
        if (p.at("t").get<std::string>() != "hvym-app-key") error = "That backup is not for an app. It may be a backup of the HEAVYMETA account itself.";
        else if (p.at("app").get<std::string>() != "inkternity") error = "That backup is for a different app.";
        else {
            out.pub = p.at("pub").get<std::string>();
            out.secret = p.at("secret").get<std::string>();
            if (!secret_matches_pub(out.secret, out.pub)) error = "That backup is damaged: its contents do not match.";
            else good = true;
        }
    } catch (...) {
        error = "That backup could not be read.";
    }
    if (!plain.empty()) OPENSSL_cleanse(plain.data(), plain.size());
    if (!good) { out = Payload{}; }
    return good;
}

bool self_test(std::string& report) {
    // heavymeta test/support/app_key_vector.json. The secret is the public
    // SEP-0005 test vector 1 phrase: never a real key.
    const std::string codeShown = "7K3M-9QXT-2HVB";
    const std::string pub = "GDRXE2BQUC3AZNPVFSCEZ76NJ3WWL25FYFK6RGZGIEKWE4SOOHSUJUJ6";
    const std::string secret = "illness spike retreat truth genius clock brain pass fit cave bargain toe";
    const std::string plaintext = "{\"t\":\"hvym-app-key\",\"v\":1,\"app\":\"inkternity\",\"pub\":\"" + pub + "\",\"secret\":\"" + secret + "\"}";
    const std::string keyHex = "36756092badde364460052a6236acae53aed5753d3e55b765b24e4905ff10e5b";
    const std::string blob =
        "{\"v\":1,\"kdf\":{\"name\":\"argon2id\",\"memoryKiB\":19456,\"iterations\":2,\"parallelism\":1,\"salt\":\"AAECAwQFBgcICQoLDA0ODw==\"},"
        "\"cipher\":\"AES-256-GCM\",\"nonce\":\"oKGio6Slpqeoqaqr\","
        "\"ct\":\"WQ/mZP84M/MDcAFLKK3nvp6q6r6Czpwfvb5DLH4X6dI5Axv+0K6tnCAvx+uKxBHwFNCaWFCafLzi6WJyglLONAmL+on6zAAZsJqhqbFXr9cmn8GSW7odqNYnZ47Zh0Ho4tgfsG6Y4gglHY6vNDKWUsVQbgyVQPvO7VoaycLSiGtsSpPslH3UgIbx2q+rZlYWQDvsdYQWmcwQuVxh0F0MtnRFzEWOzDMuAgRIZHEo5HkTy+IV9xVkNyQ7qxjXEvQqbZE=\","
        "\"mac\":\"03Dw4SxPgWtWBkYmG2QfSg==\"}";
    const std::string qrTail = "IiwibWFjIjoiMDNEdzRTeFBnV3RXQmtZbUcyUWZTZz09In0";

    bool all = true;
    auto check = [&](const char* name, bool ok, const std::string& detail = {}) {
        report += std::string(ok ? "PASS: " : "FAIL: ") + name + (detail.empty() ? "" : " (" + detail + ")") + "\n";
        all = all && ok;
    };

    std::vector<uint8_t> salt(16), nonce(12);
    for (int i = 0; i < 16; ++i) salt[i] = static_cast<uint8_t>(i);
    for (int i = 0; i < 12; ++i) nonce[i] = static_cast<uint8_t>(0xa0 + i);

    check("code normalises", normalise_code("7k3m-9qxt 2hvb") == "7K3M9QXT2HVB" && normalise_code("oIl0") == "0110" && code_is_well_formed(codeShown) && !code_is_well_formed("7K3M-9QXT-2HV"));
    uint8_t key[32] = {0};
    const bool derived = derive_key("7K3M9QXT2HVB", salt, 19456, 2, 1, key);
    check("argon2id key matches the vector", derived && to_hex(key, 32) == keyHex, derived ? to_hex(key, 32) : "derive failed");
    std::string err;
    const std::string sealed = seal_with(plaintext, codeShown, salt, nonce, err);
    check("sealing reproduces the vector's blob byte for byte", sealed == blob, err);
    Payload p;
    err.clear();
    check("the vector's blob opens under its code", open_backup(blob, codeShown, p, err) && p.pub == pub && p.secret == secret, err);
    err.clear();
    Payload wrong;
    check("a wrong code is refused", !open_backup(blob, "7K3M-9QXT-2HVC", wrong, err) && wrong.secret.empty());
    check("the phrase derives the public key", secret_matches_pub(secret, pub) && !secret_matches_pub(secret, "GA32CYGMEIFC7FVWEWMAUWVBG52ZSR7AEYCFDZZQ5KJFNBHB3FRYXEEZ"));
    err.clear();
    std::string blob2;
    const std::string qr = seal_backup(Payload{pub, secret}, "0123-4567-89AB", err, &blob2);
    Payload back;
    std::string err2;
    check("a fresh backup round-trips, from the blob and from the QR text",
          qr.rfind("hvym:appkey?d=", 0) == 0 && open_backup(blob2, "0123456789ab", back, err2) && back.secret == secret &&
          open_backup(qr, "0123-4567-89AB", back, err2), err + err2);
    const std::string vecQr = "hvym:appkey?d=" + b64_encode(reinterpret_cast<const uint8_t*>(blob.data()), blob.size(), true);
    check("QR text ends as the vector's does", vecQr.size() > qrTail.size() && vecQr.compare(vecQr.size() - qrTail.size(), qrTail.size(), qrTail) == 0,
          "length " + std::to_string(vecQr.size()));
    return all;
}

}  // namespace AppKeyBackup

#else  // __EMSCRIPTEN__: no key backup in the web player.

namespace AppKeyBackup {
std::string normalise_code(const std::string& t) { return t; }
bool code_is_well_formed(const std::string&) { return false; }
bool secret_matches_pub(const std::string&, const std::string&) { return false; }
std::string seal_backup(const Payload&, const std::string&, std::string& e, std::string*) { e = "Not available here."; return {}; }
bool open_backup(const std::string&, const std::string&, Payload&, std::string& e) { e = "Not available here."; return false; }
bool self_test(std::string& r) { r = "not available\n"; return false; }
bool derive_key(const std::string&, const std::vector<uint8_t>&, uint32_t, uint32_t, uint32_t, uint8_t*) { return false; }
std::string seal_with(const std::string&, const std::string&, const std::vector<uint8_t>&, const std::vector<uint8_t>&, std::string&) { return {}; }
}

#endif
