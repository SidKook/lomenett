// se050.h -- the SE050 secure element guards the vault key. A 32-byte HMAC
// key (the KEK) lives in the chip with a policy allowing only MAC
// sign/verify/delete (never read out). Each unlock runs the PIN hash through
// HMAC-SHA256 inside the chip, so a flash dump or cloned board is useless.
// APDU encodings from NXP Plug&Trust (se05x_APDU_impl.h / se05x_enums.h).
//
// THE 10-TRY LOCK: the chip also holds a "lock" (a UserID object) whose
// password is your PIN hash. The vault key only works for someone who opened
// the lock first. The chip itself counts wrong passwords, and after 10 in a row
// the lock is glued shut forever, so the vault key can never be used again.
// New firmware on the RP can't reset that count: the chip keeps it.
#pragma once
static bool t1LinkReset();
static int  t1SendApdu(const uint8_t *apdu, int apduLength, uint8_t *response, int responseCapacity);

#define SE_KEK_ID  0x4C4F4D01u                  // "LOM" + 1, user object range (old vaults: key with no lock)
#define SE_KEK_LEN 32
#define SE_MAX_ATTEMPTS 10                      // wrong PINs in a row before the chip locks for good

// Every vault gets its own key + lock, numbered from its random salt, so a
// new vault never has to delete an old (maybe locked) one first.
// Key = seKekId, its lock = seKekId + 1.
static uint32_t seKekId = SE_KEK_ID;
static void seUseSalt(const uint8_t *salt) { seKekId = 0x4D000000u | (salt[0] << 16) | (salt[1] << 8) | (salt[2] & 0xFE); }
static uint8_t seLastPinHash[16];               // the last PIN hash that opened the lock (to throw the lock away on PIN change)
static bool    seLastPinHashValid = false;

// TLV tags and instruction bytes used below.
#define SE_TAG_POLICY  0x11
#define SE_TAG_MAX_ATTEMPTS 0x12
#define SE_TAG_SESSION_ID   0x10
#define SE_TAG_1       0x41                     // object id / result value
#define SE_TAG_2       0x42
#define SE_TAG_3       0x43
#define SE_SW_OK       0x9000

static const uint8_t SE_SELECT_APPLET[] = { 0x00,0xA4,0x04,0x00,0x10, 0xA0,0x00,0x00,0x03,0x96,0x54,0x53,0x00,0x00,0x00,0x01,0x03,0x00,0x00,0x00,0x00, 0x00 };

// While we're logged in to the lock, every command has to be sent inside a
// "session" envelope (see seCmd). Opening the applet again ends the session.
static bool    seInSession = false;
static uint8_t seSessionId[8];

static bool seOpen() {
  uint8_t response[16];
  seInSession = false;
  if (!t1LinkReset()) return false;
  int length = t1SendApdu(SE_SELECT_APPLET, sizeof(SE_SELECT_APPLET), response, sizeof(response));
  return length >= 2 && response[length-2] == 0x90 && response[length-1] == 0x00;
}

// Parse the first TLV (short, 0x81 or 0x82 length). Returns value length or -1.
static int tlvGet(const uint8_t *data, int dataLength, uint8_t tag, const uint8_t **value) {
  if (dataLength < 2 || data[0] != tag) return -1;
  int valueLength, headerLength;
  if (data[1] < 0x80)                          { valueLength = data[1]; headerLength = 2; }
  else if (data[1] == 0x81 && dataLength >= 3) { valueLength = data[2]; headerLength = 3; }
  else if (data[1] == 0x82 && dataLength >= 4) { valueLength = (data[2] << 8) | data[3]; headerLength = 4; }
  else return -1;
  if (headerLength + valueLength > dataLength) return -1;
  *value = data + headerLength;
  return valueLength;
}
static int tlvPut(uint8_t *out, uint8_t tag, const uint8_t *value, int valueLength) {
  out[0] = tag; out[1] = valueLength; memcpy(out + 2, value, valueLength);
  return valueLength + 2;
}
// Who may do what with an object: only someone logged in as `loginId` may do `bits`.
static int tlvPutPolicy(uint8_t *out, uint32_t loginId, uint32_t bits) {
  uint8_t policy[9] = { 8, (uint8_t)(loginId >> 24), (uint8_t)(loginId >> 16), (uint8_t)(loginId >> 8), (uint8_t)loginId,
                        (uint8_t)(bits >> 24), (uint8_t)(bits >> 16), (uint8_t)(bits >> 8), (uint8_t)bits };
  return tlvPut(out, SE_TAG_POLICY, policy, 9);
}
static int tlvPutU32(uint8_t *out, uint8_t tag, uint32_t value) {
  uint8_t bigEndian[4] = { (uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value };
  return tlvPut(out, tag, bigEndian, 4);
}

// Send 80 INS P1 P2 Lc data [Le]. Returns response length (incl. status word) or -1.
static int seCmd(uint8_t ins, uint8_t p1, uint8_t p2, const uint8_t *data, int dataLength, bool expectResponse,
                 uint8_t *response, int responseCapacity, uint16_t *statusWord) {
  uint8_t apdu[80];
  *statusWord = 0;
  if (dataLength + 6 > 58) return -1;
  apdu[0] = 0x80; apdu[1] = ins; apdu[2] = p1; apdu[3] = p2; apdu[4] = dataLength;
  memcpy(apdu + 5, data, dataLength);
  int apduLength = 5 + dataLength;
  if (expectResponse) apdu[apduLength++] = 0x00;
  if (seInSession) {                    // logged in: put the command in an envelope with the session number on it
    if (apduLength + 18 > 58) return -1;
    memmove(apdu + 17, apdu, apduLength);
    apdu[0] = 0x80; apdu[1] = 0x05; apdu[2] = 0x00; apdu[3] = 0x00; apdu[4] = 12 + apduLength;   // PROCESS session command
    apdu[5] = SE_TAG_SESSION_ID; apdu[6] = 8; memcpy(apdu + 7, seSessionId, 8);
    apdu[15] = SE_TAG_1; apdu[16] = apduLength;
    apduLength += 17; apdu[apduLength++] = 0x00;
  }
  int responseLength = t1SendApdu(apdu, apduLength, response, responseCapacity);
  if (responseLength < 2) { *statusWord = 0; return -1; }
  *statusWord = (response[responseLength-2] << 8) | response[responseLength-1];
  return responseLength;
}

static bool seExists(uint32_t objectId) {
  if (!seOpen()) return false;
  uint8_t data[8]; int dataLength = tlvPutU32(data, SE_TAG_1, objectId);
  uint8_t response[16]; uint16_t statusWord;
  int responseLength = seCmd(0x04, 0x00, 0x27, data, dataLength, true, response, sizeof(response), &statusWord);   // MGMT / EXIST
  const uint8_t *value;
  int valueLength = responseLength > 2 ? tlvGet(response, responseLength - 2, SE_TAG_1, &value) : -1;
  return statusWord == SE_SW_OK && valueLength == 1 && value[0] == 0x01;
}

static bool seRandom(uint8_t *output, int count) {
  uint8_t data[4] = { SE_TAG_1, 0x02, 0x00, (uint8_t)count };
  uint8_t response[64]; uint16_t statusWord;
  int responseLength = seCmd(0x04, 0x00, 0x49, data, 4, true, response, sizeof(response), &statusWord);         // MGMT / RANDOM
  const uint8_t *value;
  int valueLength = responseLength > 2 ? tlvGet(response, responseLength - 2, SE_TAG_1, &value) : -1;
  if (statusWord != SE_SW_OK || valueLength != count) return false;
  memcpy(output, value, count);
  return true;
}

static bool seDelete(uint32_t objectId) {
  uint8_t data[8]; int dataLength = tlvPutU32(data, SE_TAG_1, objectId);
  uint8_t response[8]; uint16_t statusWord;
  seCmd(0x04, 0x00, 0x28, data, dataLength, false, response, sizeof(response), &statusWord);                     // MGMT / DELETE_OBJECT
  return statusWord == SE_SW_OK;
}

// Log in to the lock with a PIN hash. A wrong hash costs one of the 10 tries.
static bool seLogin(const uint8_t *pinHash, int pinHashLength) {
  uint8_t data[24]; int dataLength = tlvPutU32(data, SE_TAG_1, seKekId + 1);
  uint8_t response[24]; uint16_t statusWord; const uint8_t *value;
  int responseLength = seCmd(0x04, 0x00, 0x1B, data, dataLength, true, response, sizeof(response), &statusWord);   // MGMT / SESSION_CREATE
  if (statusWord != SE_SW_OK || responseLength < 3 || tlvGet(response, responseLength - 2, SE_TAG_1, &value) != 8) return false;
  memcpy(seSessionId, value, 8); seInSession = true;
  dataLength = tlvPut(data, SE_TAG_1, pinHash, pinHashLength);
  seCmd(0x04, 0x00, 0x2C, data, dataLength, false, response, sizeof(response), &statusWord);                      // MGMT / SESSION_UserID
  return statusWord == SE_SW_OK;
}

// How many tries the lock has left (10 = none used). -1 = no lock / no answer.
static int seAttemptsLeft() {
  if (!seOpen()) return -1;
  uint8_t data[8]; int dataLength = tlvPutU32(data, SE_TAG_1, seKekId + 1);
  uint8_t response[64]; uint16_t statusWord; const uint8_t *value;
  int responseLength = seCmd(0x02, 0x00, 0x3B, data, dataLength, true, response, sizeof(response), &statusWord);   // READ / ATTRIBUTES
  int valueLength = responseLength > 2 ? tlvGet(response, responseLength - 2, SE_TAG_1, &value) : -1;

  // Attributes: id(4) class(1) auth(1) wrongTries(2) owner(4) maxTries(2) ...
  int wrongTries = (value[6] << 8) | value[7], maxTries = (value[12] << 8) | value[13];
  if (maxTries != SE_MAX_ATTEMPTS) return -1;                      // not our lock, or misread: don't trust it
  return wrongTries < maxTries ? maxTries - wrongTries : 0;
}

// Throw away the current vault's key + lock (needs the PIN to have opened it since boot).
// Without that, they just stay on the chip, unused: new vaults pick new numbers.
// Delete one vault's key + lock, given the PIN hash that opens its lock.
static void seDropVault(uint32_t kekId, const uint8_t *pinHash) {
  uint32_t current = seKekId; seKekId = kekId;                      // seLogin() logs in to seKekId's lock
  if (seOpen() && seLogin(pinHash, 16)) { seDelete(kekId); seDelete(kekId + 1); }
  seOpen();                                                         // log out
  seKekId = current;
}

static void seForget() {
  if (seLastPinHashValid) seDropVault(seKekId, seLastPinHash); else seOpen();
  memset(seLastPinHash, 0, 16); seLastPinHashValid = false;
}

// Create a fresh lock (password = pinHash, 10 tries) and a fresh KEK (chip TRNG
// XOR RP ROSC) that only works for someone logged in to that lock.
static bool seKekProvision(const uint8_t *pinHash, int pinHashLength) {
  // (The old lock-less SE_KEK_ID key is not deleted here: the old vault may
  // still need it. setupPin's caller drops it once the new vault is saved.)
  if (!seOpen()) return false;                                     // chip not answering
  uint8_t lockData[48]; int lockLength = 0; uint8_t lockResponse[8]; uint16_t lockStatus;
  uint8_t maxAttempts[2] = { 0, SE_MAX_ATTEMPTS };
  lockLength += tlvPutPolicy(lockData + lockLength, seKekId + 1, 0x00040000u);   // only the lock's own login may delete it
  lockLength += tlvPut(lockData + lockLength, SE_TAG_MAX_ATTEMPTS, maxAttempts, 2);
  lockLength += tlvPutU32(lockData + lockLength, SE_TAG_1, seKekId + 1);
  lockLength += tlvPut(lockData + lockLength, SE_TAG_2, pinHash, pinHashLength);
  seCmd(0x41, 0x07, 0x00, lockData, lockLength, false, lockResponse, sizeof(lockResponse), &lockStatus);   // WRITE (auth object) / UserID
  Serial.printf("SE050: lock provision SW %04X\n", lockStatus);
  if (lockStatus != SE_SW_OK) return false;
  uint8_t key[SE_KEK_LEN], extraRandom[SE_KEK_LEN];
  if (!seRandom(key, SE_KEK_LEN)) return false;
  roscRandomBytes(extraRandom, SE_KEK_LEN);
  for (int i = 0; i < SE_KEK_LEN; i++) key[i] ^= extraRandom[i];

  uint32_t policyBits = 0x10000000u | 0x08000000u | 0x00040000u;   // ALLOW_SIGN | ALLOW_VERIFY | ALLOW_DELETE
  uint8_t data[64]; int dataLength = 0;
  dataLength += tlvPutPolicy(data + dataLength, seKekId + 1, policyBits);   // ...and only behind the lock
  dataLength += tlvPutU32(data + dataLength, SE_TAG_1, seKekId);
  dataLength += tlvPut(data + dataLength, SE_TAG_3, key, SE_KEK_LEN);
  uint8_t response[8]; uint16_t statusWord;
  seCmd(0x01, 0x05, 0x00, data, dataLength, false, response, sizeof(response), &statusWord);    // WRITE / HMAC key
  memset(key, 0, sizeof(key)); memset(extraRandom, 0, sizeof(extraRandom)); memset(data, 0, sizeof(data));
  Serial.printf("SE050: KEK provision SW %04X\n", statusWord);
  return statusWord == SE_SW_OK;
}

// mac32 = HMAC-SHA256(KEK, input), computed inside the chip. input is the PIN
// hash, which is also the lock's password: a wrong PIN uses up one try here.
static bool seKekMac(const uint8_t *input, int inputLength, uint8_t *mac32) {
  bool hasLock = seExists(seKekId + 1);                            // no lock = old vault, old key
  if (!seOpen()) return false;
  if (hasLock && !seLogin(input, inputLength)) { seOpen(); return false; }
  uint8_t data[64]; int dataLength = 0;
  dataLength += tlvPutU32(data + dataLength, SE_TAG_1, hasLock ? seKekId : SE_KEK_ID);
  uint8_t macAlgorithm = 0x19;                                     // HMAC_SHA256
  dataLength += tlvPut(data + dataLength, SE_TAG_2, &macAlgorithm, 1);
  dataLength += tlvPut(data + dataLength, SE_TAG_3, input, inputLength);
  uint8_t response[64]; uint16_t statusWord;
  int responseLength = seCmd(0x03, 0x0D, 0x45, data, dataLength, true, response, sizeof(response), &statusWord);   // CRYPTO / MAC one-shot
  if (hasLock) seOpen();                                           // log out again
  const uint8_t *value;
  int valueLength = responseLength > 2 ? tlvGet(response, responseLength - 2, SE_TAG_1, &value) : -1;
  if (statusWord != SE_SW_OK || valueLength != 32) {
    Serial.printf("SE050: MAC SW %04X (%d bytes)\n", statusWord, responseLength);
    return false;
  }
  memcpy(mac32, value, 32);
  memset(response, 0, sizeof(response));
  if (hasLock) { memcpy(seLastPinHash, input, 16); seLastPinHashValid = true; }
  return true;
}
