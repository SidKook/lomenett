// msc.h -- EDIT mode: the board appears as a USB drive "Lomenett Vault" with
// SECRETS.TXT, CARDS.TXT and 2FA.TXT. A FAT12 image is built in RAM on entry;
// host edits are parsed after writes settle and saved. Reports "no medium"
// outside EDIT mode. Also used for backup export and restore import.
#pragma once
#include <Adafruit_TinyUSB.h>
extern Print &LogRef;

#define MSC_BLOCK  512
#define MSC_BLOCKS 448                       // 224 KB: boot, 2 FAT sectors, root dir, 444 data clusters
#define MSC_FAT_SECTORS 2                    // FAT12: 446 entries x 1.5 bytes = 669 bytes
#define MSC_SECTOR_BOOT 0
#define MSC_SECTOR_FAT  1
#define MSC_SECTOR_ROOT (MSC_SECTOR_FAT + MSC_FAT_SECTORS)
#define MSC_SECTOR_DATA (MSC_SECTOR_ROOT + 1)
#define MSC_CLUSTER_SECTOR(cluster) ((cluster) - 2 + MSC_SECTOR_DATA)
#define MSC_DATA_CLUSTERS (MSC_BLOCKS - MSC_SECTOR_DATA)
#define MSC_ROOT_ENTRIES 16

#define MSC_MODE_EDIT    0
#define MSC_MODE_BACKUP  1                   // drive holds BACKUP.LMB for export
#define MSC_MODE_RESTORE 2                   // empty drive; user drops BACKUP.LMB

static uint8_t *mscSectors[MSC_BLOCKS];
static int mscSectorCount = 0;                // allocated sectors
static bool mscDiskLive = false;              // built and not yet dropped
static uint32_t mscBuiltHash[3];              // SECRETS/CARDS/2FA text as built, to spot edits
static Adafruit_USBD_MSC usb_msc;
static volatile bool mscReady = false;       // medium present
static volatile uint32_t mscLastWrite = 0;   // millis of the last host write, 0 = clean
static volatile bool mscEjected = false;
static int mscMode = MSC_MODE_EDIT;
// Backup export / restore: the encrypted vault, binary. The drive's
// BACKUP.LMB is its hex text form (2x the size), made on the fly.
struct BackupData {
  byte salt[SALT_LEN], iv[IV_LEN];
  uint8_t *cipher = nullptr;                  // cipherLength + 1 bytes
  uint32_t cipherLength = 0;
  uint8_t version = 2;                        // 1 = old file, locked with the PIN; 2 = locked with the 5-word phrase
  char phrase[40] = "";                       // whatever the user typed after "Phrase:" in the dropped file
};
static BackupData mscBackup;
static void mscBackupFree() {
  if (mscBackup.cipher) { memset(mscBackup.cipher, 0, mscBackup.cipherLength + 1); free(mscBackup.cipher); }
  mscBackup.cipher = nullptr; mscBackup.cipherLength = 0;
  memset(mscBackup.phrase, 0, sizeof(mscBackup.phrase));
}
#define BACKUP_MAX_CIPHER (256u * 1024)
// File: "LMBK2\r\n" hex(salt) "\r\n" hex(iv) "\r\n" hex(cipher) "\r\n" "Phrase: \r\n"
// The "Phrase:" line is left empty on purpose: the user types the words
// there when restoring, so they never have to spell them on the device.
static const char PHRASE_LINE[] = "Phrase: \r\n";
static uint32_t backupFileSize() { return 7 + 2 * SALT_LEN + 2 + 2 * IV_LEN + 2 + 2 * mscBackup.cipherLength + 2 + strlen(PHRASE_LINE); }
static char backupFileByte(uint32_t offset) {
  static const char HEX_DIGITS[] = "0123456789ABCDEF";
  auto hexAt = [](const uint8_t *data, uint32_t pos) { uint8_t b = data[pos / 2]; return HEX_DIGITS[(pos & 1) ? (b & 15) : (b >> 4)]; };
  if (offset < 7) return "LMBK2\r\n"[offset];
  offset -= 7;
  if (offset < 2 * SALT_LEN) return hexAt(mscBackup.salt, offset);
  offset -= 2 * SALT_LEN;
  if (offset < 2) return "\r\n"[offset];
  offset -= 2;
  if (offset < 2 * IV_LEN) return hexAt(mscBackup.iv, offset);
  offset -= 2 * IV_LEN;
  if (offset < 2) return "\r\n"[offset];
  offset -= 2;
  if (offset < 2 * mscBackup.cipherLength) return hexAt(mscBackup.cipher, offset);
  offset -= 2 * mscBackup.cipherLength;
  if (offset < 2) return "\r\n"[offset];
  offset -= 2;
  if (offset < strlen(PHRASE_LINE)) return PHRASE_LINE[offset];
  return 0;
}
static int mscVirtualStart = 0, mscVirtualSectors = 0;   // BACKUP.LMB's sectors, served by backupFileByte
static bool mscRestoreReload = false;         // vault set aside for the restore drive; reload when it closes

static const char README_TXT[] =
  "Lomenett Vault\r\n"
  "==============\r\n"
  "Edit Secrets.txt: one entry per line, fields separated by TAB:\r\n"
  "  Label <TAB> Password\r\n"
  "  Label <TAB> Username <TAB> Password\r\n"
  "  Label <TAB> Username <TAB> Password <TAB> Tabs  (Tab key presses\r\n"
  "  between username and password when typing both)\r\n"
  "  ... <TAB> Tabs <TAB> Flags <TAB> Site  (the website, e.g.\r\n"
  "  github.com, so the browser extension can find the login)\r\n"
  "Stored passwords show as ******** - leave the stars to keep a\r\n"
  "password, type over them to change it. Delete a line to remove\r\n"
  "the entry. Entries are sorted by label. Save, then eject; the\r\n"
  "device encrypts and stores it and says SAVED.\r\n"
  "\r\nOr drop a Google/Chrome or Firefox password .CSV here\r\n(name,url,username,password) and eject to import it.\r\n"
  "\r\n2FA.txt holds the 2FA (authenticator) codes, one per line:\r\n"
  "  Label <TAB> Secret\r\n"
  "  Label <TAB> Secret <TAB> Digits <TAB> Period <TAB> Flags\r\n"
  "The secret is the text key a site shows under its QR code\r\n"
  "(\"can't scan?\"), spaces allowed. Or paste the whole\r\n"
  "otpauth://totp/... link as the line. Digits default to 6,\r\n"
  "period to 30 s. Flags: E = press Enter after the code.\r\n"
  "Up to 5 one-time backup (recovery) codes can follow the\r\n"
  "flags, one per column; stored ones show as ********. Clear\r\n"
  "a column once you have used that code.\r\n"
  "Codes need the time: the device gets it over USB (see\r\n"
  "clock_sync.html, or send \"time <unix seconds>\" on the console).\r\n";
#define PW_MASK "********"
static const char *TOTP_HEADER = "Label\tSecret(Base32 or otpauth://)\tDigits\tPeriod\tFlags(E=enter F=fav)\tBackup1\tBackup2\tBackup3\tBackup4\tBackup5";
#define TOTP_SIG    "Label\tSecret("
#define SECRETS_SIG "Label\tUsername(Optional)"
#define CARDS_SIG   "Label\tCardNumber"

// ---- sector store ------------------------------------------------------------
static uint8_t *mscSector(int block, bool create) {
  if (block < 0 || block >= MSC_BLOCKS) return nullptr;
  if (!mscSectors[block] && create) {
    mscSectors[block] = (uint8_t *)calloc(1, MSC_BLOCK);
    if (mscSectors[block]) mscSectorCount++;
  }
  return mscSectors[block];
}
static uint8_t mscGetByte(uint32_t address) {
  const uint8_t *sector = mscSectors[address / MSC_BLOCK];
  return sector ? sector[address % MSC_BLOCK] : 0;
}
static bool mscSetByte(uint32_t address, uint8_t value) {
  uint8_t *sector = mscSector(address / MSC_BLOCK, true);
  if (!sector) return false;
  sector[address % MSC_BLOCK] = value;
  return true;
}
// Wipe and free every sector (the drive can hold typed passwords).
static void mscFreeDisk() {
  for (int i = 0; i < MSC_BLOCKS; i++) {
    uint8_t *sector = mscSectors[i];
    if (!sector) continue;
    mscSectors[i] = nullptr;
    memset(sector, 0, MSC_BLOCK); free(sector);
  }
  mscSectorCount = 0;
  mscDiskLive = false;
}

// ---- FAT12 image -----------------------------------------------------------
// 32-byte directory entry: 8.3 name, attributes, first cluster, size.
static void mscDirEntry(uint8_t *entry, const char *name83, uint16_t firstCluster, uint32_t size, uint8_t attributes) {
  memset(entry, 0, 32);
  memcpy(entry, name83, 11);
  entry[11] = attributes;
  entry[26] = firstCluster & 0xFF; entry[27] = firstCluster >> 8;
  entry[28] = size & 0xFF; entry[29] = (size >> 8) & 0xFF; entry[30] = (size >> 16) & 0xFF; entry[31] = size >> 24;
}
static uint16_t dirEntryCluster(const uint8_t *entry) { return entry[26] | (entry[27] << 8); }
static uint32_t dirEntrySize(const uint8_t *entry) {
  return entry[28] | (entry[29] << 8) | (entry[30] << 16) | ((uint32_t)entry[31] << 24);
}

// FAT12 packs two 12-bit entries into three bytes (which can straddle the
// two FAT sectors, so go byte by byte).
static void fat12Set(int cluster, uint16_t value) {
  uint32_t address = MSC_SECTOR_FAT * MSC_BLOCK + cluster * 3 / 2;
  uint8_t low = mscGetByte(address), high = mscGetByte(address + 1);
  if (cluster & 1) { low = (low & 0x0F) | ((value << 4) & 0xF0); high = value >> 4; }
  else             { low = value & 0xFF; high = (high & 0xF0) | ((value >> 8) & 0x0F); }
  mscSetByte(address, low); mscSetByte(address + 1, high);
}
static uint16_t fat12Get(int cluster) {
  uint32_t address = MSC_SECTOR_FAT * MSC_BLOCK + cluster * 3 / 2;
  uint8_t low = mscGetByte(address), high = mscGetByte(address + 1);
  return (cluster & 1) ? ((low >> 4) | (high << 4)) : (low | ((high & 0x0F) << 8));
}

// Write a file into consecutive clusters from firstCluster; returns the next
// free cluster, or -1 if it doesn't fit / RAM ran out.
static int mscPlaceFile(const char *name83, int dirSlot, const uint8_t *data, uint32_t size, int firstCluster) {
  int cluster = firstCluster;
  int clusterCount = (size + MSC_BLOCK - 1) / MSC_BLOCK;
  if (clusterCount == 0) clusterCount = 1;
  if (firstCluster < 2 || firstCluster - 2 + clusterCount > MSC_DATA_CLUSTERS) return -1;
  for (int i = 0; i < clusterCount; i++) {
    uint8_t *sector = mscSector(MSC_CLUSTER_SECTOR(cluster), true);
    if (!sector) return -1;
    uint32_t offset = i * MSC_BLOCK, length = size - offset;
    if (length > MSC_BLOCK) length = MSC_BLOCK;
    if (offset < size) memcpy(sector, data + offset, length);
    fat12Set(cluster, (i == clusterCount - 1) ? 0xFFF : cluster + 1);
    cluster++;
  }
  uint8_t *root = mscSector(MSC_SECTOR_ROOT, true);
  if (!root) return -1;
  mscDirEntry(&root[dirSlot * 32], name83, firstCluster, size, 0x20);
  return cluster;
}

// Appends a file's bytes straight into consecutive clusters, so building
// SECRETS.TXT for 1024 entries needs no full-size String first.
struct MscWriter {
  int firstCluster, cluster, used = 0;   // used: bytes in the current cluster
  uint32_t size = 0;
  bool ok = true;
  explicit MscWriter(int startCluster) : firstCluster(startCluster), cluster(startCluster) {
    if (startCluster < 2) ok = false;
  }
  void write(const char *data, uint32_t length) {
    while (ok && length) {
      if (used == MSC_BLOCK) {
        if (cluster + 1 >= 2 + MSC_DATA_CLUSTERS) { ok = false; return; }
        fat12Set(cluster, cluster + 1); cluster++; used = 0;
      }
      uint8_t *sector = mscSector(MSC_CLUSTER_SECTOR(cluster), true);
      if (!sector) { ok = false; return; }
      uint32_t chunk = min((uint32_t)(MSC_BLOCK - used), length);
      memcpy(sector + used, data, chunk);
      used += chunk; size += chunk; data += chunk; length -= chunk;
    }
  }
  void write(const String &text) { write(text.c_str(), text.length()); }
  // Ends the chain and adds the directory entry; returns the next free cluster or -1.
  int finish(const char *name83, int dirSlot) {
    if (!ok || cluster - 2 >= MSC_DATA_CLUSTERS || !mscSector(MSC_CLUSTER_SECTOR(cluster), true)) return -1;
    fat12Set(cluster, 0xFFF);
    uint8_t *root = mscSector(MSC_SECTOR_ROOT, true);
    if (!root) return -1;
    mscDirEntry(&root[dirSlot * 32], name83, firstCluster, size, 0x20);
    return cluster + 1;
  }
};

// Empty FAT12 volume: boot sector, FAT, volume label.
static bool mscFormat() {
  mscFreeDisk();
  mscVirtualSectors = 0;
  uint8_t *boot = mscSector(MSC_SECTOR_BOOT, true);
  uint8_t *root = mscSector(MSC_SECTOR_ROOT, true);
  if (!boot || !root) return false;
  static const uint8_t BOOT_SECTOR[] = {
    0xEB,0x3C,0x90, 'M','S','D','O','S','5','.','0',   // jump, OEM name
    0x00,0x02, 0x01, 0x01,0x00, 0x01,                   // 512 B/sector, 1 sector/cluster, 1 reserved, 1 FAT
    0x10,0x00,                                          // 16 root entries
    MSC_BLOCKS & 0xFF, MSC_BLOCKS >> 8, 0xF8,           // sector count, media
    MSC_FAT_SECTORS,0x00,                               // sectors per FAT
    0x01,0x00, 0x01,0x00, 0,0,0,0, 0,0,0,0,             // geometry, hidden, large count
    0x80, 0x00, 0x29, 0x4C,0x4F,0x4D,0x31 };            // drive, sig, serial "LOM1"
  memcpy(boot, BOOT_SECTOR, sizeof(BOOT_SECTOR));
  memcpy(boot + 43, "LOMENETT   ", 11);
  memcpy(boot + 54, "FAT12   ", 8);
  boot[510] = 0x55; boot[511] = 0xAA;
  fat12Set(0, 0xFF8); fat12Set(1, 0xFFF);                         // F8 FF FF
  mscDirEntry(&root[0], "LOMENETT   ", 0, 0, 0x08);   // volume label
  return true;
}

// SECRETS.TXT / CARDS.TXT / 2FA.TXT contents, secrets masked.
static void writeSecretsText(MscWriter &out) {
  out.write(String(SECRETS_HEADER) + "\r\n");
  for (int i = 0; i < vault.count; i++) {
    const VaultEntry &entry = vault.entries[i];
    if (entry.kind) continue;
    out.write(pwLine(entry.name, entry.username, PW_MASK, entry.tabCount, entry.pressEnter, entry.favorite, entry.icon, entry.site) + "\r\n");
  }
}
static void writeCardsText(MscWriter &out) {
  out.write("Label\tCardNumber\tExp(MM/YY)\tCVV\r\n");
  for (int i = 0; i < vault.count; i++) {
    const VaultEntry &entry = vault.entries[i];
    if (entry.kind != KIND_CARD) continue;
    out.write(String(entry.name) + "\t" + PW_MASK + "\t" + entry.expiry + "\t***\r\n");
  }
}
static void writeTotpText(MscWriter &out) {
  out.write(String(TOTP_HEADER) + "\r\n");
  for (int i = 0; i < vault.count; i++) {
    const VaultEntry &entry = vault.entries[i];
    if (entry.kind != KIND_TOTP) continue;
    String maskedCodes[TOTP_MAX_BACKUPS];
    for (int k = 0; k < entry.backupCodeCount && k < TOTP_MAX_BACKUPS; k++) maskedCodes[k] = PW_MASK;
    String line = totpLine(entry.name, PW_MASK, totpDigits(entry.expiry), totpPeriod(entry.cvv),
                           entry.pressEnter, entry.favorite, entry.icon, maskedCodes, entry.backupCodeCount);
    int markerAt = line.indexOf("\t$TOTP");
    out.write(line.substring(0, markerAt) + line.substring(markerAt + 6) + "\r\n");   // the file implies $TOTP
  }
}

static uint32_t mscSigHash(const char *header);

static bool mscBuildImage() {
  if (mscMode == MSC_MODE_RESTORE && (vault.count > 0 || vaultBlob.length() > 0)) {
    vaultForget();                          // RAM for the dropped file (~2x the vault, as hex) and its decode;
    mscRestoreReload = true;                // mscCaptureBackup() reloads it from flash
  }
  if (!mscFormat()) { mscFreeDisk(); return false; }
  const char *readme =
      mscMode == MSC_MODE_BACKUP  ? "Lomenett Vault - BACKUP\r\nCopy BACKUP.LMB somewhere safe. It is locked with\r\nthe 5-word phrase you wrote down, not your PIN. It\r\ncan be restored onto any device with that phrase.\r\nNever save the phrase inside the file you keep.\r\n" :
      mscMode == MSC_MODE_RESTORE ? "Lomenett Vault - RESTORE\r\nDrop your BACKUP.LMB file here, then eject.\r\nTo skip typing the words on the device, open a COPY\r\nof BACKUP.LMB, write them after \"Phrase:\" on the last\r\nline (spaces and case don't matter), and drop that.\r\nOtherwise you will be asked for the words (very old\r\nbackups ask for the PIN they were made with).\r\n" :
                                    README_TXT;
  int nextCluster = mscPlaceFile("README  TXT", 1, (const uint8_t*)readme, strlen(readme), 2);
  if (mscMode == MSC_MODE_BACKUP && nextCluster > 0) {      // BACKUP.LMB: FAT chain + entry, bytes made on read
    uint32_t size = backupFileSize();
    int clusterCount = (size + MSC_BLOCK - 1) / MSC_BLOCK;
    if (!mscBackup.cipher || nextCluster - 2 + clusterCount > MSC_DATA_CLUSTERS) nextCluster = -1;
    else {
      for (int i = 0; i < clusterCount; i++) fat12Set(nextCluster + i, i == clusterCount - 1 ? 0xFFF : nextCluster + i + 1);
      mscDirEntry(&mscSector(MSC_SECTOR_ROOT, true)[2 * 32], "BACKUP  LMB", nextCluster, size, 0x20);
      mscVirtualStart = MSC_CLUSTER_SECTOR(nextCluster); mscVirtualSectors = clusterCount;
      nextCluster += clusterCount;
    }
  } else if (mscMode == MSC_MODE_EDIT) {
    { MscWriter out(nextCluster); writeSecretsText(out); nextCluster = out.finish("SECRETS TXT", 2); }
    { MscWriter out(nextCluster); writeCardsText(out);   nextCluster = out.finish("CARDS   TXT", 3); }
    { MscWriter out(nextCluster); writeTotpText(out);    nextCluster = out.finish("2FA     TXT", 4); }
  }
  if (nextCluster < 0) { LogRef.println("  drive: out of RAM building image"); mscFreeDisk(); return false; }
  mscBuiltHash[0] = mscSigHash(SECRETS_SIG);
  mscBuiltHash[1] = mscSigHash(CARDS_SIG);
  mscBuiltHash[2] = mscSigHash(TOTP_SIG);
  mscDiskLive = true;
  return true;
}

// A file on the drive, read in place by following its FAT chain.
struct MscFile {
  uint16_t clusters[MSC_DATA_CLUSTERS];
  int clusterCount = 0;
  int size = 0;
  int length() const { return size; }
  char operator[](int pos) const {
    if (pos < 0 || pos >= size) return 0;
    const uint8_t *sector = mscSectors[MSC_CLUSTER_SECTOR(clusters[pos / MSC_BLOCK])];
    return sector ? (char)sector[pos % MSC_BLOCK] : 0;
  }
};
static MscFile mscFoundFile;                  // static: too big for the stack

// First file with this 3-letter extension. Returns nullptr if absent/broken.
static const MscFile *mscFindFile(const char *extension3) {
  const uint8_t *root = mscSectors[MSC_SECTOR_ROOT];
  if (!root) return nullptr;
  int firstCluster = -1; uint32_t size = 0;
  for (int i = 0; i < MSC_ROOT_ENTRIES; i++) {
    const uint8_t *entry = &root[i * 32];
    bool unusedOrDeleted = entry[0] == 0 || entry[0] == 0xE5;
    bool volumeLabelOrLongName = (entry[11] & 0x08) || (entry[11] & 0x0F) == 0x0F;
    if (unusedOrDeleted || volumeLabelOrLongName) continue;
    if (!memcmp(entry + 8, extension3, 3)) { firstCluster = dirEntryCluster(entry); size = dirEntrySize(entry); break; }
  }
  if (firstCluster < 2 || size == 0 || size > (uint32_t)MSC_DATA_CLUSTERS * MSC_BLOCK) return nullptr;
  MscFile &file = mscFoundFile;
  file.clusterCount = 0; file.size = 0;
  int needed = (size + MSC_BLOCK - 1) / MSC_BLOCK;
  int cluster = firstCluster;
  while (file.clusterCount < needed && cluster >= 2 && cluster < 2 + MSC_DATA_CLUSTERS) {
    file.clusters[file.clusterCount++] = cluster;
    cluster = fat12Get(cluster);
  }
  if (file.clusterCount == 0) return nullptr;
  file.size = file.clusterCount < needed ? file.clusterCount * MSC_BLOCK : (int)size;   // truncated chain: what's there
  return &file;
}

static String mscReadFile(const char *extension3) {
  const MscFile *file = mscFindFile(extension3);
  if (!file) return "";
  String contents; contents.reserve(file->size + 1);
  for (int k = 0; k < file->size; k++) contents += (*file)[k];
  return contents;
}

// Restore mode: decode a dropped BACKUP.LMB, in place on the drive, into
// mscBackup.
static bool mscDecodeBackup() {
  mscBackupFree();
  const MscFile *found = mscFindFile("LMB");
  if (!found) return false;
  const MscFile &file = *found;
  const int size = file.length();
  for (int k = 0; k < 4; k++) if (file[k] != "LMBK"[k]) return false;
  if (file[4] != '1' && file[4] != '2') return false;    // "LMBK1" (old, PIN) or "LMBK2" (phrase)
  auto lineEnd = [&](int from) { while (from < size && file[from] != '\n') from++; return from; };
  auto nibble = [](char ch) { return ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10; };
  auto hexDigits = [&](int from, int to) { uint32_t n = 0; for (int p = from; p < to; p++) if (isxdigit((unsigned char)file[p])) n++; return n; };
  auto decode = [&](int from, int to, uint8_t *out, uint32_t capacity) {
    uint32_t n = 0; int high = -1;
    for (int p = from; p < to && n < capacity; p++) {
      char ch = file[p];
      if (!isxdigit((unsigned char)ch)) continue;
      if (high < 0) high = nibble(ch); else { out[n++] = (high << 4) | nibble(ch); high = -1; }
    }
    return n;
  };
  int saltStart = lineEnd(0) + 1, saltEnd = lineEnd(saltStart);
  int ivStart = saltEnd + 1, ivEnd = lineEnd(ivStart);
  int cipherStart = ivEnd + 1, cipherEnd = lineEnd(cipherStart);
  if (cipherStart >= size) return false;
  if (hexDigits(saltStart, saltEnd) != 2 * SALT_LEN || hexDigits(ivStart, ivEnd) != 2 * IV_LEN) return false;
  uint32_t cipherLength = hexDigits(cipherStart, cipherEnd) / 2;
  if (cipherLength < 32 || cipherLength > BACKUP_MAX_CIPHER || (cipherLength % 16)) return false;

  uint8_t *cipher = (uint8_t*)malloc(cipherLength + 1);
  if (cipher) {
    decode(saltStart, saltEnd, mscBackup.salt, SALT_LEN);
    decode(ivStart, ivEnd, mscBackup.iv, IV_LEN);
    decode(cipherStart, cipherEnd, cipher, cipherLength);
    cipher[cipherLength] = 0;
    mscBackup.cipher = cipher; mscBackup.cipherLength = cipherLength;
    mscBackup.version = file[4] - '0';
    for (int p = cipherEnd; p + 7 <= size; p++) {          // find "Phrase:" (any case) and keep the rest of that line
      bool found = true;
      for (int k = 0; k < 7 && found; k++) found = tolower((unsigned char)file[p + k]) == "phrase:"[k];
      if (!found) continue;
      int n = 0;
      for (int q = p + 7; q < size && file[q] != '\r' && file[q] != '\n' && n < (int)sizeof(mscBackup.phrase) - 1; q++)
        mscBackup.phrase[n++] = file[q];
      mscBackup.phrase[n] = 0;
      break;
    }
  } else {
    LogRef.println("  restore: out of RAM for the backup");
  }
  return cipher != nullptr;
}
// Called when the restore drive closes: capture the file, free the drive,
// and bring back the vault set aside by mscBuildImage().
static bool mscCaptureBackup() {
  bool captured = mscDecodeBackup();
  mscFreeDisk();
  if (mscRestoreReload) { mscRestoreReload = false; vaultLoad(); }
  return captured;
}

// Find a text file by scanning the whole drive for its header line,
// ignoring FAT/directory (immune to how the host lays files out). If the
// header appears more than once, the longest copy (the edited one) wins.
// The text runs to the first zero byte. Returns its address, or -1.
static int32_t mscFindSig(const char *header, int32_t *lengthOut) {
  const int32_t diskSize = MSC_BLOCKS * MSC_BLOCK;
  int headerLength = strlen(header);
  int32_t bestStart = -1, bestLength = 0;
  for (int block = 0; block < MSC_BLOCKS; block++) {
    const uint8_t *sector = mscSectors[block];
    if (!sector) continue;
    for (int offset = 0; offset < MSC_BLOCK; offset++) {
      if (sector[offset] != (uint8_t)header[0]) continue;
      int32_t start = block * MSC_BLOCK + offset;
      if (start + headerLength >= diskSize) break;
      int k = 1;
      while (k < headerLength && mscGetByte(start + k) == (uint8_t)header[k]) k++;
      if (k < headerLength) continue;
      int32_t end = start;
      while (end < diskSize && mscGetByte(end) != 0x00) end++;   // text runs to the zero padding
      if (end - start > bestLength) { bestLength = end - start; bestStart = start; }
    }
  }
  *lengthOut = bestLength;
  return bestStart;
}

// That text with '\r' stripped, or "" if absent.
static String mscReadSig(const char *header) {
  int32_t length;
  int32_t start = mscFindSig(header, &length);
  if (start < 0) return "";
  String text; text.reserve(length + 1);
  for (int32_t k = start; k < start + length; k++) { char ch = mscGetByte(k); if (ch != '\r') text += ch; }
  return text;
}

// Hash of what mscReadSig would return, without copying it.
static uint32_t mscSigHash(const char *header) {
  int32_t length;
  int32_t start = mscFindSig(header, &length);
  uint32_t hash = 2166136261u;
  if (start < 0) return 0;
  for (int32_t k = start; k < start + length; k++) {
    uint8_t ch = mscGetByte(k);
    if (ch != '\r') hash = (hash ^ ch) * 16777619u;
  }
  return hash;
}

// ---- CSV import --------------------------------------------------------------
static int mscCsvSkipped = 0;                                  // rows skipped by the last import
static void (*mscProgress)(int done, int total) = nullptr;     // optional UI hook

// Parse one CSV record starting at *pos into fields[0..maxFields). Handles
// quoted fields with commas, quotes and newlines. Returns the field count (0 = end).
template <typename Text>                                       // String, or an MscFile read in place
static int csvRecord(const Text &csv, int *pos, int csvLength, String *fields, int maxFields) {
  int fieldIndex = 0;
  String current = "";
  bool inQuotes = false, readAnything = false;
  for (int k = 0; k < maxFields; k++) fields[k] = "";
  while (*pos < csvLength) {
    char ch = csv[(*pos)++];
    readAnything = true;
    if (inQuotes) {
      if (ch == '"') {
        if (*pos < csvLength && csv[*pos] == '"') { current += '"'; (*pos)++; }   // escaped quote
        else inQuotes = false;
      } else {
        current += ch;
      }
    }
    else if (ch == '"') inQuotes = true;
    else if (ch == ',') { if (fieldIndex < maxFields) fields[fieldIndex] = current; fieldIndex++; current = ""; }
    else if (ch == '\r') {}
    else if (ch == '\n') break;
    else current += ch;
  }
  if (fieldIndex < maxFields) fields[fieldIndex] = current;
  fieldIndex++;
  return readAnything ? fieldIndex : 0;
}

static int csvColumn(String *header, int headerCount, const char *name) {
  for (int k = 0; k < headerCount; k++) {
    String column = header[k]; column.trim();
    if (!strcasecmp(column.c_str(), name)) return k;
  }
  return -1;
}

// URL -> host without scheme, path or leading "www.".
static String csvHost(String url) {
  url.trim();
  int schemeEnd = url.indexOf("://"); if (schemeEnd >= 0) url = url.substring(schemeEnd + 3);
  int pathStart = url.indexOf('/');   if (pathStart >= 0) url = url.substring(0, pathStart);
  if (url.startsWith("www.")) url = url.substring(4);
  return url;
}

// A label that is a host becomes the site's name: "www.facebook.com" ->
// "facebook", "shop.bbc.co.uk" -> "bbc", "account.battle.net" -> "battlenet"
// (.com/.org/.edu/.gov and country endings are dropped, others joined on).
// Non-host labels ("My Bank") are returned unchanged.
static String csvSiteLabel(const String &label) {
  if (label.indexOf(' ') >= 0 || label.indexOf('.') < 0) return label;
  String host = siteNormalize(label);
  if (!host.length() || host.indexOf('.') < 0) return label;
  String baseDomain = siteBase(host);                          // "battle.net", "bbc.co.uk"
  int dot = baseDomain.indexOf('.');
  if (dot <= 0) return label;
  String name = baseDomain.substring(0, dot), suffix = baseDomain.substring(dot + 1);
  bool dropSuffix = suffix == "com" || suffix == "org" || suffix == "edu" || suffix == "gov"
                 || suffix.indexOf('.') >= 0 || suffix.length() == 2;
  return dropSuffix ? name : name + suffix;
}

static uint32_t fnv1aHash(const String &text) {
  uint32_t hash = 2166136261u;
  for (int k = 0; k < (int)text.length(); k++) hash = (hash ^ (uint8_t)text[k]) * 16777619u;
  return hash;
}

// Import a browser password CSV (Google/Chrome: name,url,username,password;
// Firefox: url,username,password; columns found from the header). One pass,
// bad rows skipped and counted, vault rewritten once at the end.
// Returns entries imported, or -1 if there's no .CSV on the drive. The CSV
// is parsed in place on the drive, and the drive is dropped afterwards (the
// caller rebuilds it), so the import never holds a second copy of the file.
static int mscImportCsv() {
  String newVault; int imported = 0, totalRows = 0;
  mscCsvSkipped = 0;
  {
    const MscFile *csvFile = mscFindFile("CSV");
    if (!csvFile) return -1;
    const MscFile &csv = *csvFile;
    int pos = 0, csvLength = csv.length();
    String header[12];
    int headerCount = csvRecord(csv, &pos, csvLength, header, 12);
    int nameColumn = csvColumn(header, headerCount, "name"), urlColumn = csvColumn(header, headerCount, "url");
    int userColumn = csvColumn(header, headerCount, "username"), passwordColumn = csvColumn(header, headerCount, "password");
    if (passwordColumn < 0) { urlColumn = 0; userColumn = 1; passwordColumn = 2; nameColumn = -1; }   // unknown header: Firefox order
    for (int k = 0; k < csvLength; k++) if (csv[k] == '\n') totalRows++;
    newVault.reserve(min(csvLength, (VAULT_MAX - vault.count) * 96) + 64);   // just the new rows

    String row[12];
    // Hashes of labels/users used by this import, to number second accounts.
    static uint32_t usedLabelHash[VAULT_MAX], usedUserHash[VAULT_MAX];
    int usedCount = 0;
    auto column = [&](int index, int fieldCount) { return (index >= 0 && index < fieldCount) ? row[index] : String(""); };
    while (pos < csvLength) {
      int fieldCount = csvRecord(csv, &pos, csvLength, row, 12);
      if (fieldCount == 0) break;
      String password = column(passwordColumn, fieldCount); password.trim();
      String username = column(userColumn, fieldCount); username.trim();
      String label;
      if (nameColumn >= 0 && nameColumn < fieldCount) { label = row[nameColumn]; label.trim(); }
      if (label.length() == 0 && urlColumn >= 0 && urlColumn < fieldCount) label = csvHost(row[urlColumn]);
      label = csvSiteLabel(label);
      if (label.length() == 0) label = "import";
      if (password.length() == 0) { mscCsvSkipped++; continue; }
      if (vault.count + imported >= VAULT_MAX) { mscCsvSkipped++; continue; }   // full
      label.replace('\t', ' '); username.replace('\t', ' '); password.replace('\t', ' ');

      String site;                                             // android:// app logins have none
      if (urlColumn >= 0 && urlColumn < fieldCount) {
        String url = row[urlColumn]; url.trim(); url.toLowerCase();
        if (url.startsWith("http://") || url.startsWith("https://")) site = siteNormalize(url);
      }
      if (label.length() > VAULT_NAME_LEN) label = label.substring(0, VAULT_NAME_LEN);
      if (username.length() > VAULT_USER_LEN) username = username.substring(0, VAULT_USER_LEN);
      if (password.length() > VAULT_PW_LEN) password = password.substring(0, VAULT_PW_LEN);

      // Same label, different user = a second account: number it ("github.com 2").
      uint32_t userHash = fnv1aHash(username), labelHash = fnv1aHash(label);
      auto labelTakenByOtherUser = [&](uint32_t hash) {
        for (int m = 0; m < usedCount; m++) if (usedLabelHash[m] == hash && usedUserHash[m] != userHash) return true;
        return false;
      };
      if (labelTakenByOtherUser(labelHash)) {
        String baseLabel = label, candidate;
        for (int number = 2; number < 1000; number++) {
          String suffix = " " + String(number);
          candidate = baseLabel.substring(0, min((int)baseLabel.length(), VAULT_NAME_LEN - (int)suffix.length())) + suffix;
          if (!labelTakenByOtherUser(fnv1aHash(candidate))) break;
        }
        label = candidate; labelHash = fnv1aHash(label);
      }
      if (usedCount < VAULT_MAX) { usedLabelHash[usedCount] = labelHash; usedUserHash[usedCount] = userHash; usedCount++; }

      // Re-importing over an entry keeps its device settings.
      int tabCount = 0; bool pressEnter = false, favorite = false; int icon = 0;
      for (int k = 0; k < vault.count; k++) {
        const VaultEntry &existing = vault.entries[k];
        if (existing.kind == KIND_PW && label == existing.name) {
          tabCount = existing.tabCount; pressEnter = existing.pressEnter; favorite = existing.favorite; icon = existing.icon;
          break;
        }
      }
      newVault += pwLine(label.c_str(), username.c_str(), password.c_str(), tabCount, pressEnter, favorite, icon, site.c_str()) + "\n";
      imported++;
      if (mscProgress && (imported % 16 == 0)) mscProgress(imported, totalRows);
    }
  }
  mscFreeDisk();                                               // the CSV is parsed; free its RAM for the save
  if (mscProgress) mscProgress(imported, totalRows);
  if (imported > 0) {
    String combined;                                           // vault, then the new rows: sort dedups (last wins)
    {
      String oldVault = std::move(vaultBlob);                  // (reloaded below if the save fails)
      String newRows = std::move(newVault);
      combined.reserve(oldVault.length() + newRows.length() + 1);
      combined += oldVault;
      { String drop = std::move(oldVault); }
      combined += newRows;
    }
    if (!vaultCommit(std::move(combined))) {
      vaultLoad();                                             // put the vault text back from flash
      LogRef.println("  CSV: save failed, vault unchanged"); return 0;
    }
  }
  reportSaveStage("serial log");
  LogRef.printf("  CSV: %d imported, %d skipped\n", imported, mscCsvSkipped);
  reportSaveStage("saved");
  return imported;
}

// ---- parsing the edited text files -----------------------------------------
// "*" to "********": the user left the stored value in place.
static bool isMasked(const String &value) {
  int maskLength = strlen(PW_MASK);
  return value.length() > 0 && value.indexOf('*') == 0
      && value == String(PW_MASK).substring(0, value.length() < maskLength ? value.length() : maskLength);
}

static int countTabs(const String &line) {
  int tabs = 0;
  for (int i = 0; i < (int)line.length(); i++) if (line[i] == '\t') tabs++;
  return tabs;
}

static int findEntryByName(int kind, const char *name) {
  for (int i = 0; i < vault.count; i++)
    if (vault.entries[i].kind == kind && !strcmp(vault.entries[i].name, name)) return i;
  return -1;
}

static bool isHeaderOrBlank(const String &line) {
  String trimmed = line; trimmed.trim();
  return !trimmed.length() || trimmed.startsWith("Label\t") || trimmed.startsWith("Label ");
}

// SECRETS.TXT -> password lines. Masked passwords, and omitted flags / site
// columns, keep the stored values.
static void parseSecretsText(const String &text, String &output) {
  forEachLine(text, [&](const String &line) {
    ParsedEntry parsed;
    if (!parseEntry(line, parsed) || parsed.isCard || parsed.isTotp) return true;
    int existing = findEntryByName(KIND_PW, parsed.label.c_str());
    if (isMasked(parsed.secret) && existing >= 0) parsed.secret = vault.entries[existing].secret;
    if (existing >= 0 && !parsed.pressEnter && !parsed.favorite && !parsed.icon && countTabs(line) < 4) {
      parsed.pressEnter = vault.entries[existing].pressEnter;
      parsed.favorite = vault.entries[existing].favorite;
      parsed.icon = vault.entries[existing].icon;
    }
    if (existing >= 0 && !parsed.site.length() && countTabs(line) < 5) parsed.site = vault.entries[existing].site;
    if (parsed.secret.length() && !isMasked(parsed.secret))
      output += pwLine(parsed.label.c_str(), parsed.username.c_str(), parsed.secret.c_str(), parsed.tabCount,
                       parsed.pressEnter, parsed.favorite, parsed.icon, siteNormalize(parsed.site).c_str()) + "\n";
    return true;
  });
}

// CARDS.TXT -> card lines. Fields split on any run of tabs/spaces (card
// fields never contain spaces). Masked number / "***" CVV keep stored values.
static void parseCardsText(const String &text, String &output) {
  forEachLine(text, [&](const String &line) {
    if (isHeaderOrBlank(line)) return true;
    String fields[4]; int fieldCount = 0;
    String current = "";
    int length = line.length();
    for (int k = 0; k <= length && fieldCount < 4; k++) {
      char ch = (k < length) ? (char)line[k] : ' ';
      if (ch == '\t' || ch == ' ') { if (current.length()) { fields[fieldCount++] = current; current = ""; } }
      else current += ch;
    }
    if (fieldCount < 3 || !fields[0].length()) return true;
    String number = fields[1], expiry = fields[2], cvv = (fieldCount > 3) ? fields[3] : "";
    int existing = findEntryByName(KIND_CARD, fields[0].c_str());
    if (isMasked(number)) number = existing >= 0 ? String(vault.entries[existing].secret) : String("");
    if ((cvv == "***" || cvv.length() == 0) && existing >= 0) cvv = vault.entries[existing].cvv;
    if (number.length()) output += cardLine(fields[0], number, expiry, cvv) + "\n";
    return true;
  });
}

#define TOTP_COLUMNS (5 + TOTP_MAX_BACKUPS)   // label, secret, digits, period, flags, backups

// Editors often save spaces where TABs were meant: a run of 2+ spaces becomes
// a TAB, a single space stays.
static String collapseSpaceRunsToTabs(const String &text) {
  String result = "";
  int spaces = 0;
  for (int k = 0; k <= (int)text.length(); k++) {
    char ch = k < (int)text.length() ? text[k] : 0;
    if (ch == ' ') { spaces++; continue; }
    if (spaces) { result += spaces >= 2 ? "\t" : " "; spaces = 0; }
    if (ch) result += ch;
  }
  return result;
}

// Split a 2FA line into columns. Returns the count; sets flagsGiven when the
// flags column was present.
static int splitTotpLine(String line, String fields[TOTP_COLUMNS], bool &flagsGiven) {
  int fieldCount = 0;
  flagsGiven = false;
  line = collapseSpaceRunsToTabs(line);
  // Single spaces only: "Label Secret Digits Period ..." splits on spaces when the 3rd word is a number.
  if (line.indexOf('\t') < 0 && line.indexOf("otpauth://") < 0) {
    int space1 = line.indexOf(' ');
    int space2 = space1 < 0 ? -1 : line.indexOf(' ', space1 + 1);
    int space3 = space2 < 0 ? -1 : line.indexOf(' ', space2 + 1);
    if (space2 > 0 && isAllDigits(line.substring(space2 + 1, space3 < 0 ? line.length() : space3))) line.replace(' ', '\t');
  }
  if (line.indexOf('\t') >= 0) {
    int pos = 0;
    while (fieldCount < TOTP_COLUMNS) {
      int tab = line.indexOf('\t', pos);
      if (tab == -1) { fields[fieldCount++] = line.substring(pos); break; }
      fields[fieldCount++] = line.substring(pos, tab);
      pos = tab + 1;
    }
    for (int k = 0; k < fieldCount; k++) fields[k].trim();
    if (fields[0].startsWith("otpauth://")) {                  // link with no label: shift right
      for (int k = fieldCount < TOTP_COLUMNS ? fieldCount : TOTP_COLUMNS - 1; k > 0; k--) fields[k] = fields[k - 1];
      fields[0] = "";
      if (fieldCount < TOTP_COLUMNS) fieldCount++;
    }
    flagsGiven = fieldCount >= 5;
    // Flags never contain spaces: words after them in the flags column are backup codes.
    if (fieldCount >= 5 && fields[4].indexOf(' ') >= 0) {
      String words[TOTP_COLUMNS]; int wordCount = 0, pos2 = 0;
      String flagsColumn = fields[4];
      while (wordCount < TOTP_COLUMNS && pos2 < (int)flagsColumn.length()) {
        int space = flagsColumn.indexOf(' ', pos2);
        if (space < 0) space = flagsColumn.length();
        if (space > pos2) words[wordCount++] = flagsColumn.substring(pos2, space);
        pos2 = space + 1;
      }
      bool firstWordIsFlags = wordCount > 0;
      for (int k = 0; k < (int)words[0].length() && firstWordIsFlags; k++)
        firstWordIsFlags = strchr("EeFfIi0123456789", words[0][k]) != nullptr;
      String laterColumns[TOTP_COLUMNS]; int laterCount = 0;
      for (int k = 5; k < fieldCount; k++) laterColumns[laterCount++] = fields[k];
      fieldCount = 4;
      fields[fieldCount++] = firstWordIsFlags ? words[0] : "";
      for (int k = firstWordIsFlags ? 1 : 0; k < wordCount && fieldCount < TOTP_COLUMNS; k++) fields[fieldCount++] = words[k];
      for (int k = 0; k < laterCount && fieldCount < TOTP_COLUMNS; k++) fields[fieldCount++] = laterColumns[k];
    }
  } else {                                                     // no tabs: "[Label ]otpauth://..." or "Label Secret"
    int linkAt = line.indexOf("otpauth://");
    if (linkAt >= 0) {
      fields[0] = line.substring(0, linkAt); fields[0].trim();
      fields[1] = line.substring(linkAt);
      fieldCount = 2;
    } else {
      int space = line.indexOf(' ');
      if (space > 0) {
        fields[0] = line.substring(0, space);
        fields[1] = line.substring(space + 1); fields[1].trim();
        fieldCount = 2;
      }
    }
  }
  return fieldCount;
}

// 2FA.TXT -> 2FA lines: Label<TAB>Secret[<TAB>Digits<TAB>Period<TAB>Flags<TAB>Backup1..5].
// The secret may be an otpauth:// link (label then optional). Masked
// secret/backups keep stored values; an empty backup column drops that code.
static void parseTotpText(const String &text, String &output) {
  int skippedLines = 0;
  forEachLine(text, [&](const String &line) {
    if (isHeaderOrBlank(line)) return true;
    String trimmed = line; trimmed.trim();
    String fields[TOTP_COLUMNS]; bool flagsGiven;
    int fieldCount = splitTotpLine(trimmed, fields, flagsGiven);

    if (fieldCount >= 2 && fields[1].startsWith("otpauth://")) {   // link supplies secret, label and defaults
      int digits, period; String linkLabel, linkSecret;
      if (!totpParseUri(fields[1], linkLabel, linkSecret, digits, period)) {
        skippedLines++;
        LogRef.printf("  2FA: bad or non-SHA1 link skipped\n");
        return true;
      }
      if (!fields[0].length()) fields[0] = linkLabel;
      fields[1] = linkSecret;
      if (fieldCount < 3 || !fields[2].length()) fields[2] = String(digits);
      if (fieldCount < 4 || !fields[3].length()) fields[3] = String(period);
      if (fieldCount < 4) fieldCount = 4;
    }
    if (fieldCount < 2 || fields[0].length() == 0) { skippedLines++; return true; }

    fields[0].replace('\t', ' ');
    if (fields[0].length() > VAULT_NAME_LEN) fields[0] = fields[0].substring(0, VAULT_NAME_LEN);
    int existing = findEntryByName(KIND_TOTP, fields[0].c_str());
    char secret[VAULT_PW_LEN + 1] = "";
    bool secretOk;
    if (isMasked(fields[1])) {
      secretOk = existing >= 0;
      if (secretOk) strncpy(secret, vault.entries[existing].secret, VAULT_PW_LEN);
    } else {
      secretOk = totpNormalize(fields[1].c_str(), secret, sizeof(secret));
    }
    if (secretOk) {
      bool pressEnter = false, favorite = false; int icon = 0;
      if (flagsGiven) {                                        // reuse the password flag parser
        ParsedEntry flagsOnly;
        parseEntry(String("x\tu\tp\t0\t") + fields[4], flagsOnly);
        pressEnter = flagsOnly.pressEnter; favorite = flagsOnly.favorite; icon = flagsOnly.icon;
      } else if (existing >= 0) {
        pressEnter = vault.entries[existing].pressEnter; favorite = vault.entries[existing].favorite; icon = vault.entries[existing].icon;
      }
      String storedCodes[TOTP_MAX_BACKUPS], codes[TOTP_MAX_BACKUPS];
      int storedCount = existing >= 0 ? totpBackups(existing, storedCodes) : 0, codeCount = 0;
      for (int k = 0; k < TOTP_MAX_BACKUPS && 5 + k < fieldCount; k++) {
        String code = fields[5 + k];
        if (isMasked(code)) { if (k < storedCount) codes[codeCount++] = storedCodes[k]; }
        else if (code.length()) codes[codeCount++] = code.substring(0, TOTP_BACKUP_LEN);
      }
      output += totpLine(fields[0].c_str(), secret, totpDigits(fieldCount > 2 ? fields[2].c_str() : ""),
                         totpPeriod(fieldCount > 3 ? fields[3].c_str() : ""), pressEnter, favorite, icon, codes, codeCount) + "\n";
    } else {
      skippedLines++;
      LogRef.printf("  2FA: '%s' skipped (secret is not base32, or longer than %d characters)\n", fields[0].c_str(), VAULT_PW_LEN);
    }
    memset(secret, 0, sizeof(secret));
    return true;
  });
  if (skippedLines) LogRef.printf("  2FA: %d line(s) skipped\n", skippedLines);
}

// Read the three text files back out of the host-edited image and save the
// result if it changed. Refuses to replace a vault with nothing.
// If the text changed, the drive is dropped (to free its RAM for the save)
// and the caller rebuilds it; if not, it is left alone (hosts like macOS
// write their own files, which must not cause a remount loop). Order keeps
// RAM down on a full vault: 2FA first (its backup codes are read from
// vaultBlob), then vaultBlob is freed before SECRETS.TXT is copied out.
static bool mscParseVault() {
  if (mscSigHash(SECRETS_SIG) == mscBuiltHash[0] && mscSigHash(CARDS_SIG) == mscBuiltHash[1]
      && mscSigHash(TOTP_SIG) == mscBuiltHash[2]) { LogRef.println("  edit: unchanged"); return true; }
  bool hadEntries = vault.count > 0;
  uint32_t oldLength = vaultBlob.length();
  String otherLines = "";                                      // 2FA + cards (small)
  { String totpText = mscReadSig(TOTP_SIG);    if (totpText.length()) parseTotpText(totpText, otherLines); }
  { String cardsText = mscReadSig(CARDS_SIG);  if (cardsText.length()) parseCardsText(cardsText, otherLines); }
  { String drop = std::move(vaultBlob); }                      // vaultCommit compares by vaultBlobHash
  String newVault = "";
  {
    String secretsText = mscReadSig(SECRETS_SIG);
    mscFreeDisk();
    newVault.reserve(max(oldLength, (uint32_t)secretsText.length()) + otherLines.length() + 1024);
    newVault += otherLines;
    { String drop = std::move(otherLines); }
    if (secretsText.length()) parseSecretsText(secretsText, newVault);
  }
  if (newVault.length() == 0 && hadEntries) {
    LogRef.println("  edit: empty - kept vault"); vaultLoad(); return false;
  }
  if (!vaultCommit(std::move(newVault), true)) { vaultLoad(); return false; }
  return true;
}

// Commit an edit session: a dropped CSV wins (import), else the edited text
// files. *imported = CSV count, or -1 for a text-file edit.
static bool mscCommitEdit(int *imported) {
  int csvImported = mscImportCsv();
  if (csvImported >= 0) { *imported = csvImported; return csvImported > 0; }
  *imported = -1;
  return mscParseVault();
}

// ---- TinyUSB callbacks
// Requests can span several blocks; a missing sector reads as zeros, and an
// all-zero write to one is not stored.
static int32_t mscRead(uint32_t block, void *buffer, uint32_t length) {
  if (block >= MSC_BLOCKS || block + (length + MSC_BLOCK - 1) / MSC_BLOCK > MSC_BLOCKS) return -1;
  uint8_t *out = (uint8_t *)buffer;
  for (uint32_t done = 0; done < length; done += MSC_BLOCK, block++) {
    uint32_t chunk = min((uint32_t)MSC_BLOCK, length - done);
    const uint8_t *sector = mscSectors[block];
    if (sector) memcpy(out + done, sector, chunk);
    else if (mscVirtualSectors && (int)block >= mscVirtualStart && (int)block < mscVirtualStart + mscVirtualSectors) {
      uint32_t base = (block - mscVirtualStart) * MSC_BLOCK;
      for (uint32_t k = 0; k < chunk; k++) out[done + k] = backupFileByte(base + k);
    }
    else memset(out + done, 0, chunk);
  }
  return length;
}
static volatile uint32_t mscWrites = 0;
static int32_t mscWrite(uint32_t block, uint8_t *buffer, uint32_t length) {
  if (!mscDiskLive) return -1;
  if (block >= MSC_BLOCKS || block + (length + MSC_BLOCK - 1) / MSC_BLOCK > MSC_BLOCKS) return -1;
  for (uint32_t done = 0; done < length; done += MSC_BLOCK, block++) {
    uint32_t chunk = min((uint32_t)MSC_BLOCK, length - done);
    const uint8_t *data = buffer + done;
    if (!mscSectors[block]) {
      bool allZero = true;
      for (uint32_t k = 0; k < chunk && allZero; k++) allZero = data[k] == 0;
      if (allZero) continue;
    }
    uint8_t *sector = mscSector(block, true);
    if (!sector) { LogRef.println("  drive: out of RAM for host write"); return -1; }
    memcpy(sector, data, chunk);
  }
  mscLastWrite = millis(); mscWrites++;
  return length;
}
static void mscFlush() {}
static bool mscReadyCallback() { return mscReady; }
static bool mscStartStop(uint8_t, bool start, bool loadEject) { if (loadEject && !start) mscEjected = true; return true; }

static void mscBegin() {
  usb_msc.setID("Nulenke", "Lomenett Vault", "1.0");
  usb_msc.setCapacity(MSC_BLOCKS, MSC_BLOCK);
  usb_msc.setReadWriteCallback(mscRead, mscWrite, mscFlush);
  usb_msc.setReadyCallback(mscReadyCallback);
  usb_msc.setStartStopCallback(mscStartStop);
  usb_msc.setUnitReady(false);
  usb_msc.begin();
}
static void mscReenumerate() { if (TinyUSBDevice.mounted()) { TinyUSBDevice.detach(); delay(150); TinyUSBDevice.attach(); } }
static void mscEnterBuilt() { mscLastWrite = 0; mscEjected = false; mscReady = true; usb_msc.setUnitReady(true); mscReenumerate(); }
static bool mscEnter() {
  if (!mscBuildImage()) { mscReady = false; usb_msc.setUnitReady(false); return false; }
  mscEnterBuilt(); return true;
}
static void mscLeave() { mscReady = false; usb_msc.setUnitReady(false); mscReenumerate(); mscFreeDisk(); }
// After a commit that dropped the drive: rebuild it and remount, so the host
// sees the saved state.
static void mscRemountIfDropped() {
  if (mscDiskLive) return;
  mscReady = false; usb_msc.setUnitReady(false);
  if (mscBuildImage()) mscEnterBuilt(); else mscReenumerate();
}
