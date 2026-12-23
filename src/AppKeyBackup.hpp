#pragma once
// App key backup: the HEAVYMETA phone app holds a copy of this install's key.
//
// Contract: ../heavymeta/docs/APP-KEY-BACKUP.md (that file is the authority).
// One rule: the key only leaves this device as ciphertext under a code that
// does not travel with it. No network call carries any of this.
//
//   Backup:  the phone shows a one-time code, the artist types it here, and
//            seal_backup() gives the QR text to show. The screen only ever
//            shows ciphertext.
//   Restore: the phone shares an encrypted blob (the artist emails it to
//            themselves) and shows a new code. open_backup() decrypts it and
//            hands back the secret for DevKeys::restore_from_input.
//
// Blob: the HEAVYMETA app's BackupCodec format, unchanged. argon2id over the
// normalised code, then AES-256-GCM with no associated data.

#include <cstdint>
#include <string>
#include <vector>

namespace AppKeyBackup {

// The code as the key derivation takes it: uppercase, dashes and spaces removed.
std::string normalise_code(const std::string& typed);

// 12 Crockford base32 characters (no I, L, O, U) once normalised.
bool code_is_well_formed(const std::string& typed);

struct Payload {
    std::string pub;      // G...
    std::string secret;   // the recovery phrase, or S...
};

// True when `secret` (a 12/24-word phrase or an S... seed) derives `pub`.
bool secret_matches_pub(const std::string& secret, const std::string& pub);

// Encrypts this install's key under the code. Returns the text for the QR
// ("hvym:appkey?d=..."), or "" with `error` set. The blob JSON itself is
// returned in `blobOut` when given.
std::string seal_backup(const Payload& p, const std::string& code, std::string& error,
                        std::string* blobOut = nullptr);

// Decrypts a pasted blob under the code and checks it: the right kind of blob,
// for this app, and a secret that really is the key it names.
bool open_backup(const std::string& pastedBlob, const std::string& code, Payload& out, std::string& error);

// Runs the shared known-answer vector (heavymeta test/support/app_key_vector.json,
// copied into the source) and a round trip. One line per check; true when all pass.
bool self_test(std::string& report);

// Building blocks, exposed for the self test.
bool derive_key(const std::string& normalisedCode, const std::vector<uint8_t>& salt,
                uint32_t memoryKiB, uint32_t iterations, uint32_t parallelism, uint8_t out[32]);
std::string seal_with(const std::string& plaintext, const std::string& code,
                      const std::vector<uint8_t>& salt, const std::vector<uint8_t>& nonce, std::string& error);

}  // namespace AppKeyBackup
