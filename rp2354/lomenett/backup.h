// backup.h -- portable encrypted backup, keyed by the PIN only (no board ID,
// no SE050) so it restores onto a new device. Restoring re-binds it to that
// device's SE050. Plain hex text file:
//
//   LMBK1
//   hex(salt 16)
//   hex(iv 16)
//   hex(AES-128-CBC(PIN_CHECK_MARKER "\n" vault lines))   key = PBKDF2(PIN, salt)
#pragma once

// The backup is kept binary in mscBackup (msc.h); the drive shows its hex
// file form, generated on the fly (backupFileByte), and a dropped file is
// decoded in place (mscCaptureBackup). A 1024-entry backup is ~190 KB of
// hex, too big to hold as text next to the vault.

// Encrypt the vault under `pin` into mscBackup. False if out of RAM.
static bool makeBackup(const String &pin) {
  mscBackupFree();
  byte salt[SALT_LEN], iv[IV_LEN];
  roscRandomBytes(salt, SALT_LEN); roscRandomBytes(iv, IV_LEN);
  byte key[16];
  pbkdf2_hmac_sha256((const byte*)pin.c_str(), pin.length(), salt, SALT_LEN, PBKDF2_ITERATIONS, key, 16);   // salt only: portable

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
  mscBackup.cipher = buffer; mscBackup.cipherLength = paddedLength;
  return true;
}

// Restore the captured backup with its PIN; that PIN becomes this device's
// PIN. A wrong PIN is caught on the first blocks and leaves the backup in
// place for another try.
static bool restoreBackup(const String &pin) {
  BackupData &backup = mscBackup;
  size_t markerLength = strlen(PIN_CHECK_MARKER);
  if (!backup.cipher || backup.cipherLength < 32 || (backup.cipherLength % 16)) return false;

  byte key[16];
  pbkdf2_hmac_sha256((const byte*)pin.c_str(), pin.length(), backup.salt, SALT_LEN, PBKDF2_ITERATIONS, key, 16);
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
  setupPin(pin);                         // bind to this device's SE050 under the backup PIN
  return vaultCommit(std::move(lines));
}
