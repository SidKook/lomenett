// backup.h -- portable encrypted backup. It is locked with a 5-word phrase
// the device makes up and the user writes down (not the PIN, and not the
// board ID or SE050), so it restores onto any device. Plain hex text file:
//
//   LMBK2
//   hex(salt 16)
//   hex(iv 16)
//   hex(AES-128-CBC(PIN_CHECK_MARKER "\n" vault lines))   key = PBKDF2(phrase letters, salt, 200000)
//
// A 4-digit PIN has only 10,000 choices, so a thief with the file could
// try them all in seconds. 5 random words have about a quadrillion choices,
// and each guess is made 40x slower, so trying them all would take ages.
// Old "LMBK1" files (locked with the PIN, 5000 rounds) can still be restored.
#pragma once
#include "words.h"

#define BACKUP_ITERATIONS 200000   // how many times the phrase gets stirred: ~4 s here, painfully slow for a guesser

// Make up a new random phrase like "ABLE ACID ACRE AGED ALOE" into out (25 bytes).
// Roll a 1024-sided die 5 times and look each roll up in the word list.
static void makePhrase(char *out) {
  uint8_t chip[8] = {0}, rosc[8];
  seRandom(chip, 8);                             // dice from the SE050 (if it answers)...
  roscRandomBytes(rosc, 8);                      // ...mixed with dice from the RP, so one bad source isn't enough
  uint64_t bits = 0;
  for (int i = 0; i < 8; i++) bits = (bits << 8) | (uint8_t)(chip[i] ^ rosc[i]);
  for (int w = 0; w < 5; w++) {
    int n = (bits >> (10 * w)) & (PHRASE_WORD_COUNT - 1);   // 10 bits = one roll of the 1024-sided die
    memcpy(out + 5 * w, PHRASE_WORDS + 4 * n, 4);
    out[5 * w + 4] = (w < 4) ? ' ' : 0;
  }
  bits = 0; memset(chip, 0, 8); memset(rosc, 0, 8);
}

// The phrase's letters only, upper case: "able acid..." and "ABLEACID..." unlock the same.
static String phraseLetters(const char *phrase) {
  String letters;
  for (; *phrase; phrase++) if (isalpha((unsigned char)*phrase)) letters += (char)toupper((unsigned char)*phrase);
  return letters;
}

// The backup is kept binary in mscBackup (msc.h); the drive shows its hex
// file form, generated on the fly (backupFileByte), and a dropped file is
// decoded in place (mscCaptureBackup). A 1024-entry backup is ~190 KB of
// hex, too big to hold as text next to the vault.

// Encrypt the vault under the phrase into mscBackup. False if out of RAM.
static bool makeBackup(const char *phrase) {
  String secret = phraseLetters(phrase);
  mscBackupFree();
  byte salt[SALT_LEN], iv[IV_LEN];
  roscRandomBytes(salt, SALT_LEN); roscRandomBytes(iv, IV_LEN);
  byte key[16];
  pbkdf2_hmac_sha256((const byte*)secret.c_str(), secret.length(), salt, SALT_LEN, BACKUP_ITERATIONS, key, 16);   // salt only: portable

  size_t markerLength = strlen(PIN_CHECK_MARKER);
  size_t length = markerLength + 1 + vaultBlob.length();     // PIN_CHECK_MARKER "\n" vault lines
  size_t paddedLength = ((length + 15) / 16) * 16;
  uint8_t *buffer = (uint8_t*)calloc(paddedLength + 1, 1);
  if (!buffer) { memset(key, 0, 16); return false; }
  memcpy(buffer, PIN_CHECK_MARKER, markerLength);
  buffer[markerLength] = '\n';
  memcpy(buffer + markerLength + 1, vaultBlob.c_str(), vaultBlob.length());
  byte ivWorking[IV_LEN]; memcpy(ivWorking, iv, IV_LEN);
  cbcEncryptInPlace(buffer, paddedLength, key, ivWorking);
  memset(key, 0, 16);

  memcpy(mscBackup.salt, salt, SALT_LEN); memcpy(mscBackup.iv, iv, IV_LEN);
  mscBackup.cipher = buffer; mscBackup.cipherLength = paddedLength; mscBackup.version = 2;
  return true;
}

// Restore the captured backup. New files: `typed` is the 5-word phrase, and
// the entries move into this vault under the PIN you already have. Old
// LMBK1 files: `typed` is their PIN, which becomes this device's PIN.
// A wrong secret is caught on the first blocks and leaves the backup in
// place for another try. On false, restoreError says why (for the screen).
static const char *restoreError = "";
static bool restoreBackup(const String &typed) {
  bool usesPhrase = mscBackup.version == 2;
  restoreError = usesPhrase ? "WRONG PHRASE" : "WRONG PIN";
  String secret = usesPhrase ? phraseLetters(typed.c_str()) : typed;
  BackupData &backup = mscBackup;
  size_t markerLength = strlen(PIN_CHECK_MARKER);
  if (!backup.cipher || backup.cipherLength < 32 || (backup.cipherLength % 16)) return false;

  byte key[16];
  pbkdf2_hmac_sha256((const byte*)secret.c_str(), secret.length(), backup.salt, SALT_LEN,
                     usesPhrase ? BACKUP_ITERATIONS : PBKDF2_ITERATIONS, key, 16);
  byte head[32], iv[IV_LEN];
  memcpy(head, backup.cipher, sizeof(head)); memcpy(iv, backup.iv, IV_LEN);
  cbcDecryptInPlace(head, sizeof(head), key, iv);
  bool pinCorrect = !memcmp(head, PIN_CHECK_MARKER, markerLength) && head[markerLength] == '\n';
  memset(head, 0, sizeof(head));
  if (!pinCorrect) { memset(key, 0, 16); return false; }

  memcpy(iv, backup.iv, IV_LEN);
  cbcDecryptInPlace(backup.cipher, backup.cipherLength, key, iv);
  memset(key, 0, 16);
  backup.cipher[backup.cipherLength] = 0;                    // (allocated one byte longer)
  String lines = String((char*)(backup.cipher + markerLength + 1));
  mscBackupFree();
  if (!usesPhrase) {                     // old file: bind to this device's SE050 under the backup PIN
    if (!setupPin(secret)) { restoreError = "CHIP ERROR"; return false; }   // no chip: never save it unprotected
    if (!vaultCommit(std::move(lines))) { pinChangeUndo(); restoreError = "SAVE FAILED"; return false; }
    pinChangeKeep();
    return true;
  }
  if (!vaultCommit(std::move(lines))) { restoreError = "SAVE FAILED"; return false; }
  return true;
}
