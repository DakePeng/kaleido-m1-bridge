#include <Arduino.h>
/* 
 * Copyright (c) 2023 Tuan Phan <pttuan@gmail.com>.
 * 
 * This program is free software: you can redistribute it and/or modify  
 * it under the terms of the GNU General Public License as published by  
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but 
 * WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU 
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License 
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */
#include "BluetoothSerial.h"
#include "driver/gpio.h"

#ifdef USE_PIN
const char *pin = "1234";
#endif

String device_name = "Kaleido-M1";

#if !defined(CONFIG_BT_ENABLED) || !defined(CONFIG_BLUEDROID_ENABLED)
#error Bluetooth is not enabled! Please run `make menuconfig` to and enable it
#endif

#if !defined(CONFIG_BT_SPP_ENABLED)
#error Serial Bluetooth not available or not enabled. It is only available for the ESP32 chip.
#endif

BluetoothSerial SerialBT;

// Mac: Artisan can connect over Bluetooth SPP *or* the USB serial port
// (57600 8N1). Replies go back on whichever link the command arrived on.
// USB must stay clean for Artisan, so debug logging is off by default;
// uncomment to get the original log on USB (then use Artisan over Bluetooth only).
//#define DEBUG_LOG
#ifdef DEBUG_LOG
#define DBG(...) Serial.printf(__VA_ARGS__)
#else
#define DBG(...)
#endif

Stream *mArtisan = &SerialBT;

//kaleido global variables
int mState, mStatePad, mNum, mNumPad, mTimeout;
int mKey, mKaleidoPad, mPadBytes;
char mArray[200];
char mArrayPad[32];
int mETmp, mBTmp;
int mETd, mBTd; // tenths digit of ET/BT, M1 sends e.g. "TC1:29.55"
int mDrum, mSmoke, mPower, mSV;
int mInitDelay;
// Heating is on only between Artisan's "heating on" (PID;ON) and "heating off"
// (PID;OFF) or DROP. Setpoints that arrive while it is off are remembered but
// not acted on: Artisan sends one at every ON and keeps streaming them after
// DROP (rest of the background, then its default SV), and a touch of the SV
// slider sends one too - none of those may start the heater by themselves.
bool mHeatOn = false;

// Artisan's "heating on" button only sends PID;ON (plus tuning), never an SV:
// it expects a TC4 that already knows its setpoint. So we keep the last SV
// Artisan gave us and fall back to the usual charge temperature for preheat.
#define PREHEAT_SV 165
int mArtisanSV = 0;

// Last commands Artisan sent (READ polls excluded), dumped by "LOG". Lets us see
// what Artisan really does instead of guessing from the roaster's behaviour.
struct { uint32_t ms; char txt[36]; } mCmdLog[160];
unsigned mCmdLogN = 0;

//artisan global variables
char mBTCmd[64];
int mBTCur;

void setup() {
  // 57600 = default baud of Artisan's "Kaleido Legacy" machine setup, so the USB
  // link keeps working whenever Artisan falls back to its defaults.
  Serial.begin(57600);
  Serial1.begin(57600, SERIAL_8N1, 25, 26);
  Serial2.begin(57600, SERIAL_8N1, 16, 17);
  // UART idles high: pull the RX pins up so an unconnected Pad port (GPIO25)
  // doesn't float and feed noise bytes into the Pad state machine.
  gpio_pullup_en(GPIO_NUM_25);
  gpio_pullup_en(GPIO_NUM_16);
  delay(50);
  while (Serial1.available())
    Serial1.read();
  SerialBT.begin(device_name); //Bluetooth device name
  DBG("The device with name \"%s\" is started.\nNow you can pair it with Bluetooth!\n\r", device_name.c_str());

  #ifdef USE_PIN
    SerialBT.setPin(pin);
    DBG("Using PIN");
  #endif

  // global setup
  mState = mStatePad = 0;
  mNum = mNumPad = 0;
  mTimeout = 0;
  mKaleidoPad = mPadBytes = 0;
  mETmp = mBTmp = mETd = mBTd = mPower = mSmoke = mDrum = mSV = 0;
  
  // artisan setup
  mBTCur = 0;
}

/* For catching communication between Kaleido and its pad */
// void snipper() {
//   int avail;
//   int c, flag = 0;
//   avail = Serial2.available();
//   if (avail > 0) {
//     DBG("Serial2:\n\r");
//     flag = 1;
//   }
//   while (avail--) {
//     c = Serial2.read();
//     Serial1.write(c);
//     DBG("%02x ", c);
//   }
//   if (flag) {
//     DBG("\n\r");
//   }
//   flag = 0;
//   avail = Serial1.available();
//   if (avail > 0) {
//     DBG("Serial1:\n\r");
//     flag = 1;
//   }
//   while (avail--) {
//     c = Serial1.read();
//     Serial2.write(c);
//     DBG("%02x ", c);
//   }
//   if (flag) {
//     DBG("\n\r");
//   }
//   delay(20);
// }

void kaleido_send(char array[], int len)
{
  DBG("Sending to Kaleido:\n\r");
  for (int i = 0; i < len; i++) {
    Serial2.write(array[i]);
    DBG("%02x ", array[i]);
  }
  DBG("\n\r");
}

void kaleido_send_encode(char array[], int len)
{
  for (int i = 0; i < len; i++) {
    array[i] = array[i] ^ mKey;
  }
  kaleido_send(array, len);
}

void kaleido_pad_send_char(char c)
{
  if (mKaleidoPad)
    Serial1.write(c);
}

char kaleido_decode(char c)
{
  return c ^ mKey;
}

char kaleido_encode(char c)
{
  return c ^ mKey;
}

int kaleido_encode_digits(int val, char array[], int idx, bool encode)
{
  char encode_digit[]  = {0x6b, 0x4b, 0x2b, 0x0b, 0x6f, 0x4f, 0x2f, 0x0f, 0x63, 0x43};
  int tmp, tmp1, num_digit;

  // count number of digit needed
  num_digit = 1;
  tmp = val;
  tmp1 = 1;
  while (tmp > 9) {
    tmp /= 10;
    tmp1 *=10;
    num_digit++;
  }
  while (tmp1 > 0) {
    tmp = val / tmp1;
    for (int i = 0; i < sizeof(encode_digit); i++) {
      if (i == tmp) {
        if (encode)
          array[idx++] = encode_digit[i];
        else
          array[idx++] = i + '0';
      }
    }
    val -= (tmp * tmp1);
    tmp1 /= 10;
  };
  return num_digit;
}

enum KALEIDO_INFO_IDX {
  SV_IDX = 1,
  BT_IDX = 3,
  ET_IDX = 4,
  POWER_IDX = 5,
  DRUM_IDX = 7,
  SMOKE_IDX = 8,
}; // base 1

int kaleido_decode_digits(int idx, int num_digit)
{
  char encode_digit[]  = {0x6b, 0x4b, 0x2b, 0x0b, 0x6f, 0x4f, 0x2f, 0x0f, 0x63, 0x43};
  int i, pos, ret = 0; 
  char c;

  pos = 0;
  for (i = 0; i < mNum; i++) {
    if (mArray[i] == 0x23)
      pos++;
    if (pos == idx) {
      pos = i + 1;
      break;
    }
  }
  if (i == mNum)
    return -1;

  while (num_digit-- > 0 && (pos < mNum)) {
    c = mArray[pos++];
    for (i = 0; i < sizeof(encode_digit); i++) {
      if (encode_digit[i] == c) {
        ret = ret * 10 + i;
        break;
      }
    }
    if (i == sizeof(encode_digit))
      return ret;
  }

  return ret;
}

// First digit after the decimal point of field idx (0 if there is none).
// Whole degrees alone make Artisan's rate-of-rise curve jump in 1 degree steps.
int kaleido_decode_tenths(int idx)
{
  char encode_digit[]  = {0x6b, 0x4b, 0x2b, 0x0b, 0x6f, 0x4f, 0x2f, 0x0f, 0x63, 0x43};
  int pos = 0, seen = 0;

  for (; pos < mNum && seen < idx; pos++)
    if (mArray[pos] == 0x23)
      seen++;
  while (pos < mNum && mArray[pos] != 0x37) { // 0x37 = '.'
    if (!memchr(encode_digit, mArray[pos], sizeof(encode_digit)))
      return 0; // field ended without a decimal point
    pos++;
  }
  if (pos + 1 < mNum)
    for (int i = 0; i < (int)sizeof(encode_digit); i++)
      if (encode_digit[i] == mArray[pos + 1])
        return i;
  return 0;
}

void kaleido_parse_info()
{
  int val;

  if (mArray[0] != 0)
    return;

  /* Read temperature
     Bean temp at offset 22
     ET temp at offset 33 */
  val = kaleido_decode_digits(BT_IDX, 3);
  if (val == -1) {
    DBG("Error decode Bean temp\n\r");
    return;
  }
  mBTmp = val;
  mBTd = kaleido_decode_tenths(BT_IDX);

  val = kaleido_decode_digits(ET_IDX, 3);
  if (val == -1) {
    DBG("Error decode Enviroment temp\n\r");
    return;
  }
  mETmp = val;
  mETd = kaleido_decode_tenths(ET_IDX);

  val = kaleido_decode_digits(DRUM_IDX, 3);
  if (val != -1)
    mDrum = val;
  else
    mDrum = 0;

  val = kaleido_decode_digits(SMOKE_IDX, 3);
  if (val != -1)
    mSmoke = val;
  else
    mSmoke = 0;

  val = kaleido_decode_digits(POWER_IDX, 3);
  if (val != -1)
    mPower = val;
  else
    mPower = 0;

  val = kaleido_decode_digits(SV_IDX, 3);
  if (val != -1)
    mSV = val;
  else
    mSV = 0;

  DBG("Parsed info:\n\r");
  DBG("\tET: %d BT: %d Power: %d Smoke: %d Drum %d SV %d\n\r",
                  mETmp, mBTmp, mPower, mSmoke, mDrum, mSV);
}

void kaleido_service()
{
  int avail, c, flag = 0;
  char reset0[] = {0xff};
  char reset1[] = {0x08,0x01,0x03,0x07,0x0f,0x1f,0x3f,0x7f};
  char reset2[] = {0x16, 0x20};

  avail = Serial2.available();
  if (avail > 0) {
    DBG("Serial2(mState:%d mNum:%d):\n\r", mState, mNum);
    flag = 1;
  }
  while (avail--) {
    c = Serial2.read();
    kaleido_pad_send_char(c);
    DBG("%02x ", c);
    switch(mState) {
    case 0:
    case 1:
    case 2:
      if (mNum < sizeof(reset1)) {
        if (reset1[mNum] == c)
          mNum++;
        else
          mNum = 0;
      } 
      if (mNum == sizeof(reset1)) {
        if (!mKaleidoPad)
          kaleido_send(reset2, sizeof(reset2));
        mNum = 0;
        mState++;
      }
      break;
    case 3:
      if (mNum == 0) {
        if (reset2[mNum] == c)
          mNum++;
      } else {
        mNum = 0;
        if (mKaleidoPad)
          mState = 7;
        else
          mState++;
      }
      break;
    case 4:
      /* First char will be mKey */ 
      mKey = c;
      mArray[mNum++] = kaleido_decode(c);
      mInitDelay = 0;
      mState++;
      break;
    case 5:
      /* reset sequence done by KaleidoPad */
      if (mInitDelay == 400)
      {
        char seq0[] = {0,0x1,0x38,0x6C,0x8,0xC,0x7B,0x14,0x3C,0x3C,0x45,0x44,0x77};
        char seq1[] = {0,0x1,0x68,0x18,0x4F,0x2C,0x4,0x4B,0x7B,0x6B,0x45,0x44,0x77,0x0,0x1,0x68,0x18,0x4F,0x2C,0x4,0x2B,0x7B,0x6B,0x45,0x44,0x77};
        char seq2[] = {0,0x1,0x8,0x5C,0x6C,0x3C,0x58,0x34,0x60,0xB,0x8,0x68,0x5C,0x5C,0x7C,0x7B,0x6B,0x45,0x44,0x77,0x0,0x1,0x68,0x28,0x14,0x7C,0x18,0x7B,0x2B,0x2B,0x2B,0x4B,0xF,0x63,0x4B,0x4B,0x4B,0xB,0x45,0x44,0x77,0x0,0x1,0x1C,0x5C,0x6C,0x3C,0xC,0x2C,0x5C,0x28,0x45,0x44,0x77};
        kaleido_send_encode(seq0, sizeof(seq0));
        kaleido_send_encode(seq1, sizeof(seq1));
        kaleido_send_encode(seq2, sizeof(seq2));
        mInitDelay = 0;
        mState++;
      } else
        mInitDelay++;
      break;
    case 6:
    case 7:
      if (mInitDelay == 50)
      {
        char seq0[] = {0,0x1,0x1C,0x5C,0x6C,0x3C,0xC,0x2C,0x5C,0x28,0x45,0x44,0x77};
        kaleido_send_encode(seq0, sizeof(seq0));
        mInitDelay = 0;
        mState++;
      } else
        mInitDelay++;
      break;
    case 8:
      mTimeout = 0;
      if (mNum >= (int)sizeof(mArray))
        mNum = 0; // no 0x77 terminator seen: drop the frame instead of overflowing
      mArray[mNum++] = kaleido_decode(c);
      if (kaleido_decode(c) == 0x77) {
        kaleido_parse_info();
        mNum = 0;
      }
      break;
    }
  }
  if (flag) {
    DBG("\n\r");
  }

  flag = 0;
  avail = Serial1.available();
  if (avail > 0) {
    DBG("Serial1(mStatePad:%d mNumPad:%d):\n\r", mStatePad, mNumPad);
    // A real Pad opens with 0xff + an 8 byte reset sequence. One stray noise
    // byte must not flip us into passive Pad mode, where we stop talking to M1.
    mPadBytes += avail;
    if (mPadBytes >= 8)
      mKaleidoPad = 1;
    flag = 1;
  }
  while (avail--) {
    c = Serial1.read();
    Serial2.write(c);
    DBG("%02x ", c);
    switch (mStatePad) {
    case 0:
      mStatePad++;
      mNumPad = 0;
      break;
    case 1:
      if (reset1[mNumPad] == c)
        mNumPad++;
      else
        mNumPad = 0;
      if (mNumPad == sizeof(reset1)) {
        mNumPad = 0;
        mStatePad++;
        mNum = 0;
        mState = 2;
      }
      break;
    case 2:
      if (mNumPad == 0) {
        if (reset2[mNumPad] == c)
          mNumPad++;
      } else {
        mNumPad = 0;
        mStatePad++;
      }
      break;
    case 3:
      /* normaly operation */
      mArrayPad[mNumPad++] = c;
      if (mNumPad >= sizeof(reset1)) {
        for (int i = 0; i < mNumPad - sizeof(reset1);) {
          int j;
          for (j = 0; j < sizeof(reset1);) {
            if (mArrayPad[i++] != reset1[j++])
              break;
          }
          if (j == sizeof(reset1)) {
            /* Pad requests reset */
            mState = 2;
            mStatePad = 2;
            mNumPad = 0;
            mNum = 0;
          }
        }
      }
      if (kaleido_decode(c) == 0x77 || mNumPad == sizeof(mArrayPad))
        mNumPad = 0;
      break;
    }
  }
  if (flag) {
    DBG("\n\r");
  }

  if (!mKaleidoPad) {
    if (mState == 0) {
      kaleido_send(reset0, sizeof(reset0));
      mState++;
    } else if (mState == 1) {
      kaleido_send(reset1, sizeof(reset1));
      mState++;
      mNum = 0;
    } else if (mState == 2) {
      kaleido_send(reset2, sizeof(reset2));
      mState++;
      mNum = 0;
    }
  }

  if (!mNum) {
    if (mTimeout == 1000) {
      //Reset Kaleido due to timeout
      if (!mKaleidoPad) {
        kaleido_send(reset1, sizeof(reset1));
        mState = 2;
      }
      mTimeout = 0;
    } else
      mTimeout++;
  } else
    mTimeout = 0;
}

enum {
  CMD_SV,
  CMD_HPM,
  CMD_OT1,
  CMD_OT2,
  CMD_IO3,
  CMD_COOLER,
};

int kaleido_cmd_inject_value(char array[], int len, int val, int idx, int num_digit)
{
  int count = kaleido_encode_digits(val, array, idx, true);
  int new_len = len - (num_digit - count);
  for (int i = idx + count; i < new_len; i++)
    array[i] = array[i + (num_digit - count)];

  return new_len;
}

extern bool mBootSafe;
bool is_over_temp();

void kaleido_send_cmd(int cmd, int val)
{
  if ((cmd == CMD_OT1 || cmd == CMD_SV) && val > 0 && (!mBootSafe || is_over_temp())) {
    DBG("Refused cmd %d val %d: unsafe state (bootSafe=%d overTemp=%d)\n\r",
        cmd, val, mBootSafe ? 1 : 0, is_over_temp() ? 1 : 0);
    return;
  }
  switch (cmd) {
  case CMD_SV:
    {
      char data[] = {0,0x1,0x8,0x5C,0x6C,0x70,0x68,0x54,0x7B,0x58,0x45,0x44,0x77,0,0x1,0x8,0x6C,0x58,0x28,0x6C,0x58,0x4C,0x6C,0x14,0x70,0x5C,0x58,0x6C,0x7B,0x0,0x0,0x0,0x45,0x44,0x77};
      char data1[] = {0,0x1,0x8,0x6C,0x14,0x68,0x58,0x4C,0x6C,0x14,0x70,0x5C,0x58,0x6C,0x45,0x44,0x77};
      if (val > 230) {
        DBG("Set SV: %d not valid\n\r", val);
        return;
      }
      DBG("Sending sv:%d\n\r", val);
      if (val == 0)
        // turn off heat completely
        kaleido_send_encode(data1, sizeof(data1));
      else {
        int new_len = kaleido_cmd_inject_value(data, sizeof(data), val, 29, 3);
        kaleido_send_encode(data, new_len);
      }
    }
    break;
  case CMD_HPM:
    {
      char data[] = {0,0x1,0x8,0x5C,0x6C,0x70,0x68,0x54,0x7B,0x58,0x45,0x44,0x77};
      if (!val)
        data[9] = 0x54;
      DBG("Sending HPM:%d\n\r", val);
      kaleido_send_encode(data, sizeof(data));
    }
    break;
  case CMD_OT1:
    {
      char data[] = {0,0x1,0x8,0x5C,0x6C,0x70,0x68,0x54,0x7B,0x54,0x45,0x44,0x77,0,0x1,0x8,0x5C,0x6C,0x70,0x5C,0x58,0x6C,0x50,0x34,0x1C,0x68,0x14,0xC,0x5C,0x28,0x7B,0x4B,0x7B,0x0,0x0,0x0,0x45,0x44,0x77};
      if (val > 100 || val < 0) {
        DBG("Set OT1: %d not valid\n\r", val);
        return;
      }
      DBG("Sending OT1(power):%d\n\r", val);
      int new_len = kaleido_cmd_inject_value(data, sizeof(data), val, 33, 3);
      kaleido_send_encode(data, new_len);
    }
    break;
  case CMD_OT2:
    {
      char data[] = {0,0x1,0x8,0x5C,0x6C,0x8,0x54,0x14,0x10,0x5C,0x8,0x68,0x5C,0x5C,0x7C,0x7B,0x0,0x0,0x0,0x45,0x44,0x77};
      if (val > 100 || val < 0) {
        DBG("Set OT2: %d not valid\n\r", val);
        return;
      }
      DBG("Sending OT2(smoke):%d\n\r", val);
      int new_len = kaleido_cmd_inject_value(data, sizeof(data), val, 16, 3);
      kaleido_send_encode(data, new_len);
    }
    break;
  case CMD_IO3:
    {
      char data[] = {0,0x1,0x8,0x5C,0x6C,0x28,0x14,0x74,0x74,0x5C,0x28,0x8,0x68,0x5C,0x5C,0x7C,0x7B,0x0,0x0,0x0,0x45,0x44,0x77};
      if (val > 100 || val < 0) {
        DBG("Set IO3: %d not valid\n\r", val);
        return;
      }
      DBG("Sending IO3(drum):%d\n\r", val);
      int new_len = kaleido_cmd_inject_value(data, sizeof(data), val, 17, 3);
      kaleido_send_encode(data, new_len);
    }
    break;
  case CMD_COOLER:
    {
      char data_on[] = {0,0x1,0x8,0x5C,0x6C,0x3C,0x58,0x34,0x60,0xB,0x8,0x68,0x5C,0x5C,0x7C,0x7B,0x4B,0x6B,0x6B,0x45,0x44,0x77};
      char data_off[] = {0,0x1,0x8,0x5C,0x6C,0x3C,0x58,0x34,0x60,0xB,0x8,0x68,0x5C,0x5C,0x7C,0x7B,0x6B,0x45,0x44,0x77};
      DBG("Sending cooler:%d\n\r", val);
      if (val)
        kaleido_send_encode(data_on, sizeof(data_on));
      else
        kaleido_send_encode(data_off, sizeof(data_off));
    }
    break;
  }
}

void cmdlog(const char *txt)
{
  unsigned i = mCmdLogN++ % (sizeof(mCmdLog) / sizeof(mCmdLog[0]));
  mCmdLog[i].ms = millis();
  strlcpy(mCmdLog[i].txt, txt, sizeof(mCmdLog[i].txt));
}

/* Artisan-passthrough heater control with hardware safety rules.
 *
 * Artisan's own software PID drives the heater via OT1 commands, which are passed on to the M1
 * as they come (lifting M1's SV ceiling to CEILING_SV once, since in manual mode the M1 ignores
 * heater power while BT is above its own SV). Before CHARGE, Artisan's "heating on" (PID;ON)
 * uses the M1's own auto-heat to preheat to Artisan's SV.
 *
 * Safety rules always enforced by the ESP32:
 *  - Heater off at boot as soon as a valid BT frame is read (mBootSafe).
 *  - Watchdog: if Artisan goes quiet for WATCHDOG_MS while driving the heater, heater off and
 *    lock out (mArtisanLocked) until explicit OT1 0, PID;ON, CHARGE, or COOL END.
 *  - Independent ET (MAX_ET) and BT (MAX_BT) over-temperature cut + lockout.
 *  - OT1 0, PID;OFF, and DROP (EVT;8) cut heating immediately. */
#define WATCHDOG_MS 5000
#define MAX_BT 235
#define MAX_ET 260
// In manual mode the M1 still treats its own SV as a ceiling: no heat while BT is above it (tested
// 2026-11-03: manual 60% did nothing with SV 100 and BT 117). So passthrough raises the SV to this first.
#define CEILING_SV 225
uint32_t mLastArtisanMs;
float mLastBt;
bool mBootSafe = false; // true only after a valid BT frame has been read and boot heater-off sent
bool mCeilingUp = false; // the M1's SV is at CEILING_SV, so the manual power Artisan sends takes effect
bool mArtisanLocked = false; // latched by watchdog/over-temp/DROP/PID;OFF until OT1 0, PID;ON, CHARGE, or COOL END
int mPassOut = 0;

void mode_cmd(String cmd)
{
  if (cmd.length() > 5) {
    String m = cmd.substring(5);
    if (m == "KIT") {
      mArtisan->print("MODE refused: ARTISAN only\n");
      return;
    }
    if (m != "ARTISAN") {
      mArtisan->print("MODE unknown: ARTISAN only\n");
      return;
    }
  }
  mArtisan->print("MODE ARTISAN\n");
}

float bean_temp() { return mBTmp + mBTd / 10.0f; }

bool is_over_temp() { return bean_temp() > MAX_BT || mETmp > MAX_ET; }

bool parse_strict_int(const String &s, int &out)
{
  if (s.length() == 0 || s.length() > 4)
    return false;
  int v = 0;
  for (unsigned int i = 0; i < s.length(); i++) {
    char ch = s[i];
    if (ch < '0' || ch > '9')
      return false;
    v = v * 10 + (ch - '0');
  }
  out = v;
  return true;
}

// ARTISAN mode: Artisan's software PID output (or heater slider) straight to the M1, no prior PID;ON required
bool pass_ot1(String val)
{
  val.trim();
  bool explicit_zero = false;
  int out = 0;
  if (val == "UP") {
    out = mPassOut + 5;
  } else if (val == "DOWN") {
    out = mPassOut - 5;
  } else if (parse_strict_int(val, out)) {
    explicit_zero = (out == 0);
  } else {
    return false; // reject invalid/trailing-junk OT1 without touching heater or lock
  }
  out = constrain(out, 0, 100);
  if (out == 0) {
    mHeatOn = false;
    mCeilingUp = false;
    if (explicit_zero && mBootSafe && !is_over_temp())
      mArtisanLocked = false;
    kaleido_send_cmd(CMD_OT1, 0);
    mPassOut = 0;
    return true;
  }
  if (!mBootSafe)
    return true; // refuse positive heating until boot heater-off has been sent
  if (mArtisanLocked)
    return true; // watchdog or over-temp latched: require explicit OT1 0, PID;ON, or CHARGE to resume
  if (is_over_temp())
    return true; // over-temperature safety: refuse heating while hot
  mHeatOn = true;
  if (!mCeilingUp) { // the SV command switches the M1 to auto; the OT1 right after puts it back to manual
    kaleido_send_cmd(CMD_SV, CEILING_SV);
    mCeilingUp = true;
    cmdlog("ARTISAN drives the heater");
  }
  kaleido_send_cmd(CMD_OT1, out);
  mPassOut = out;
  return true;
}

void ctrl_service()
{
  static uint32_t last;
  uint32_t now = millis();
  if (now - last < 1000)
    return;
  last = now;

  // The M1 keeps its last manual power for ever, and a USB glitch reboots the ESP32 (it runs off USB
  // power), losing Artisan. So at boot, as soon as the M1's frames can be read (they carry the key
  // our commands are encoded with), switch the heater off. (2026-11-03: after a disconnect mid-roast
  // the M1 sat at 75% with nothing in control.)
  // Likewise, a quiet Artisan (USB out, computer asleep or crashed) means heater off, not "carry on".
  if (mHeatOn && mCeilingUp && now - mLastArtisanMs > WATCHDOG_MS) {
    mHeatOn = false;
    mCeilingUp = false;
    mArtisanLocked = true;
    mPassOut = 0;
    kaleido_send_cmd(CMD_OT1, 0);
    kaleido_send_cmd(CMD_SV, 0);
    cmdlog("ARTISAN watchdog: heater off");
    return;
  }
  if (!mBootSafe && mBTmp > 0 && bean_temp() <= 300) {
    mBootSafe = true;
    kaleido_send_cmd(CMD_OT1, 0);
    kaleido_send_cmd(CMD_SV, 0);
    cmdlog("boot: heater off");
  }
  if (mETmp > MAX_ET) {
    mHeatOn = false;
    mCeilingUp = false;
    mPassOut = 0;
    mArtisanLocked = true;
    kaleido_send_cmd(CMD_OT1, 0);
    kaleido_send_cmd(CMD_SV, 0);
    cmdlog("over-temperature");
    return;
  }
  float bt = bean_temp(), prev = mLastBt;
  if (bt > MAX_BT && bt <= 300) {
    mLastBt = bt;
    mHeatOn = false;
    mCeilingUp = false;
    mPassOut = 0;
    mArtisanLocked = true;
    kaleido_send_cmd(CMD_OT1, 0);
    kaleido_send_cmd(CMD_SV, 0);
    cmdlog("over-temperature");
    return;
  }
  mLastBt = bt;
  if (bt <= 0 || bt > 300 || (prev > 0 && fabsf(bt - prev) > 15))
    return; // a garbled frame: skip this second (and the next, which jumps back)
}

void artisan_send_ok()
{
  DBG("Sending init ok\n\r");
  mArtisan->write('#');
  mArtisan->write('1');
  mArtisan->write('\n');
}

void artisan_send_err()
{
  DBG("Sending init error\n\r");
  mArtisan->write('@');
  mArtisan->write('1');
  mArtisan->write('\n');
}

int artisan_info_inject_value(char array[], int len, int val, int idx, int num_digit)
{
  int count = kaleido_encode_digits(val, array, idx, false);
  int new_len = len - (num_digit - count);
  for (int i = idx + count; i < new_len; i++)
    array[i] = array[i + (num_digit - count)];

  return new_len;
}

void artisan_send_current_info()
{
  char line[48];
  int len = snprintf(line, sizeof(line), "0,%d.%d,%d.%d,%d,%d,%d,C\n",
                     mETmp, mETd, mBTmp, mBTd, mPower, mSmoke, mSV);

  DBG("Sending current info :%s\r", line);
  mArtisan->write((const uint8_t *)line, len);
}

void artisan_cmd_set_sv(String sv)
{
  DBG("Parsing sv:%s\n\r", sv.c_str());
  if (sv.toInt() > 0)
    mArtisanSV = sv.toInt();
  if (mCeilingUp) {
    cmdlog("ARTISAN: SV ignored"); // the M1 would leave manual for its own auto-heat
    return;
  }
  if (!mHeatOn) {
    DBG("SV kept for later: heating is off\n\r");
    return;
  }
  int sv_val = sv.toInt();
  if (sv_val > 0 && (!mBootSafe || is_over_temp())) {
    DBG("SV refused: unsafe state (bootSafe=%d overTemp=%d)\n\r",
        mBootSafe ? 1 : 0, is_over_temp() ? 1 : 0);
    return;
  }
  //Set SV temp
  kaleido_send_cmd(CMD_SV, sv_val);
}

void artisan_cmd_set_hpm(String mode)
{
  DBG("Parsing hpa mode:%s\n\r", mode.c_str());
  if (mode == "A") {
    kaleido_send_cmd(CMD_HPM, 1);
  } else {
    kaleido_send_cmd(CMD_HPM, 0);
  }
}

bool artisan_cmd_set_ot1(String val)
{
  // Do NOT stop auto-heat here: STOPAUTOHEAT switches M1's heater off as a
  // whole, and a manual power only takes effect while heating is switched on.
  DBG("Parsing ot1:%s\n\r", val.c_str());
  val.trim();
  int parsed = 0;
  bool is_up = (val == "UP");
  bool is_down = (val == "DOWN");
  if (!is_up && !is_down && (!parse_strict_int(val, parsed) || parsed < 0 || parsed > 100))
    return false;
  return pass_ot1(val);
}

void artisan_cmd_set_ot2(String val)
{
  DBG("Parsing ot2:%s\n\r", val.c_str());
  if (val == "UP") {
    // increase smoke 5
    mSmoke += 5;
    if (mSmoke > 100)
      mSmoke = 100;
    // set smoke
    kaleido_send_cmd(CMD_OT2, mSmoke);
  } else if (val == "DOWN") {
    // decrease smoke 5
    mSmoke -= 5;
    if (mSmoke < 0)
      mSmoke = 0;
    // set smoke
    kaleido_send_cmd(CMD_OT2, mSmoke);
  } else
    // set smoke
    kaleido_send_cmd(CMD_OT2, val.toInt());
}

void artisan_cmd_set_io3(String val)
{
  DBG("set io3:%s\n\r", val.c_str());
  // set roller
  kaleido_send_cmd(CMD_IO3, val.toInt());
}

void artisan_cmd_set_cooler(String mode)
{
  DBG("set cooler mode:%s\n\r", mode.c_str());
  if (mode == "ON") {
    // set cooler on
    kaleido_send_cmd(CMD_COOLER, 1);
  } else {
    // set cooler off
    kaleido_send_cmd(CMD_COOLER, 0);
  }
}

bool artisan_process_cmd(String cmd)
{
  String type, parameters;
  int pos;

  if (cmd.length() == 0)
    return false;
  if (cmd == "READ") {
    artisan_send_current_info();
    return true;
  }
  if (cmd == "MODE" || cmd.startsWith("MODE;")) {
    mode_cmd(cmd);
    return true;
  }
  if (cmd == "LOG") {
    unsigned n = sizeof(mCmdLog) / sizeof(mCmdLog[0]);
    mArtisan->printf("LOG now=%lu heat=%d sv=%d mode=ARTISAN\n", (unsigned long)millis(), mHeatOn, mSV);
    for (unsigned i = mCmdLogN > n ? mCmdLogN - n : 0; i < mCmdLogN; i++)
      mArtisan->printf("%lu %s\n", (unsigned long)mCmdLog[i % n].ms, mCmdLog[i % n].txt);
    mArtisan->print("END\n");
    return true;
  }
  {
    unsigned n = sizeof(mCmdLog) / sizeof(mCmdLog[0]);
    // A roast is ~400 SV updates: keep only the first and the latest of each
    // uninterrupted run so they don't push everything else out of the log.
    if (mCmdLogN >= 2 && cmd.startsWith("PID;SV;") &&
        !strncmp(mCmdLog[(mCmdLogN - 1) % n].txt, "PID;SV;", 7) &&
        !strncmp(mCmdLog[(mCmdLogN - 2) % n].txt, "PID;SV;", 7))
      mCmdLogN--;
    unsigned i = mCmdLogN++ % n;
    mCmdLog[i].ms = millis();
    strlcpy(mCmdLog[i].txt, cmd.c_str(), sizeof(mCmdLog[i].txt));
  }

  pos = cmd.indexOf(';');
  if (pos == -1) {
    pos = cmd.indexOf(',');
    if (pos == -1) {
      DBG("Failed to parse cmd: %s\n\r", cmd.c_str());
      return false;
    }
  }

  type = cmd.substring(0, pos);
  parameters = cmd.substring(pos + 1);

  DBG("type:%s parameters:%s\n\r", type.c_str(), parameters.c_str());

  if (type == "CHAN") {
    // The channel map is Artisan's ET/BT wiring choice for a real TC4 (default
    // "1200", the old Kaleido settings file used "2100"). We always answer READ
    // as ET,BT, so accept whatever map Artisan asks for.
    artisan_send_ok();
    return true;
  }
  if (type == "EVT") {
    if (parameters == "1") {
      // Artisan's PID takes over at CHARGE (pidOnCHARGE)
      mHeatOn = false;
      mCeilingUp = false;
      if (mBootSafe && !is_over_temp())
        mArtisanLocked = false;
      mPassOut = 0;
      kaleido_send_cmd(CMD_OT1, 0); // immediately stop SV preheat for a clean soak
      kaleido_send_cmd(CMD_SV, 0);
      cmdlog("CHARGE: Artisan drives");
      return true;
    }
    if (parameters == "8") {
      DBG("Turn off heater and on cooler\n\r");
      mHeatOn = false;
      mCeilingUp = false;
      mPassOut = 0;
      mArtisanLocked = true;
      kaleido_send_cmd(CMD_OT1, 0); // manual power too, not just auto-heat
      kaleido_send_cmd(CMD_SV, 0);
      kaleido_send_cmd(CMD_COOLER, 1);
      return true;
    }
    if (parameters == "9") {
      DBG("Cool end, stop cooler\n\r");
      kaleido_send_cmd(CMD_COOLER, 0);
      if (mBootSafe && !is_over_temp())
        mArtisanLocked = false;
      return true;
    }
  }
  if (type == "UNITS") {
    // just accept anythings
    artisan_send_ok();
    return true;
  }
  if (type == "FILT") {
    // just accept anythings
    artisan_send_ok();
    return true;
  }
  if (type == "SV") {
    artisan_cmd_set_sv(parameters);
    return true;
  }
  if (type == "HPM") {
    artisan_cmd_set_hpm(parameters);
    return true;
  }
  if (type == "OT1") {
    return artisan_cmd_set_ot1(parameters);
  }
  if (type == "OT2") {
    artisan_cmd_set_ot2(parameters);
    return true;
  }
  if (type == "IO3") {
    artisan_cmd_set_io3(parameters);
    return true;
  }
  if (type == "CLDN") {
    artisan_cmd_set_cooler(parameters);
    return true;
  }
  if (type == "PID") {
    // Artisan's "heating off" button (PIDoff). Its SV slider can't reach 0, so
    // this is the way to leave auto-heat without a DROP event.
    if (parameters == "OFF") {
      mHeatOn = false;
      mCeilingUp = false;
      mPassOut = 0;
      mArtisanLocked = true; // latch off so stray software-PID OT1 cannot re-ignite
      kaleido_send_cmd(CMD_OT1, 0);
      kaleido_send_cmd(CMD_SV, 0);
      return true;
    }
    if (parameters == "ON") {
      if (!mBootSafe || is_over_temp()) {
        cmdlog("PID ON refused");
        return true;
      }
      mHeatOn = true;
      mCeilingUp = false;
      mArtisanLocked = false;
      kaleido_send_cmd(CMD_SV, mArtisanSV > 0 ? mArtisanSV : PREHEAT_SV);
      return true;
    }
    pos = parameters.indexOf(';');
    if (pos == -1) {
      DBG("Failed to parse cmd: %s\n\r", cmd.c_str());
      return false;
    }
    type = parameters.substring(0, pos);
    parameters = parameters.substring(pos + 1);
    if (type == "SV") {
      artisan_cmd_set_sv(parameters);
      return true;
    }
  }

  DBG("Unknown type %s %s\n\r", type.c_str(), parameters.c_str());
  return false;
}

// One line buffer per link, so stray bytes on one link (e.g. noise on the
// USB UART) can never corrupt a command arriving on the other.
struct ArtisanLink {
  Stream &io;
  char buf[64];
  int cur;
  bool overflow;
};

void artisan_poll(ArtisanLink &l)
{
  int c;

  while (l.io.available()) {
    c = l.io.read();
    if (c == '\n') {
      if (l.overflow) {
        l.cur = 0;
        l.overflow = false;
        continue;
      }
      //Process command
      l.buf[l.cur] = '\0';
      DBG("Received: %s\n\r", l.buf);
      mArtisan = &l.io;
      String cmd = String(l.buf);
      cmd.trim(); // tolerate \r\n
      if (artisan_process_cmd(cmd))
        mLastArtisanMs = millis();
      DBG("Processed command\n\r");
      l.cur = 0;
    } else if (c == 0) {
      l.overflow = true;
    } else if (l.overflow) {
      continue;
    } else if (l.cur < (int)sizeof(l.buf) - 1) {
      l.buf[l.cur++] = c;
    } else {
      l.overflow = true; // oversize/garbage line: drop until '\n' instead of parsing tail
    }
  }
}

void artisan_service()
{
  static ArtisanLink bt = {SerialBT, {0}, 0, false};
  artisan_poll(bt);
  // In DEBUG_LOG builds replies share the USB port with the log: fine for
  // poking at it by hand, not for Artisan.
  static ArtisanLink usb = {Serial, {0}, 0, false};
  artisan_poll(usb);
}

/* Enumulating communicaton with kaleido pad */
// void snipper_cmd() {
//   int avail, c, idx;
//   int flag = 0;
//   char array1[] = {0,0x6F,0x44,0x0,0x58,0x70,0x6C,0x23,0x57,0x44,0x0,0x70,0x68,0x54,0x23,0x58,0x44,0x0,0x6C,0x18,0x4B,0x23,0x4B,0x4B,0x37,0x6B,0x6B,0x44,0x0,0x6C,0x18,0x2B,0x23,0x4B,0x63,0x37,0x4F,0x6B,0x44,0x0,0x70,0x6C,0x4B,0x68,0x23,0x6B,0x44,0x0,0x70,0x6C,0x4B,0x68,0x54,0x70,0x2C,0x23,0x6B,0x44,0x0,0x28,0x74,0x9,0x69,0x23,0x6B,0x44,0x0,0x8,0x54,0x9,0x69,0x23,0x6B,0x44,0x0,0x3C,0xB,0x9,0x69,0x23,0x6B,0x44,0x77};
//   char array2[] = {1,0x3C,0xC,0x2C,0x5C,0x28,0x23,0x54,0x58,0x37,0x2C,0x2B,0x6B,0x6F,0x2B,0x4F,0x45,0x77};
//   int array_len;

//   avail = Serial1.available();
//   if (avail > 0) {
//     DBG("Serial1 state %d num %d:\n\r", mState, mNum);
//     flag = 1;
//   }
//   while (avail--) {
//     c = Serial1.read();
//     DBG("%02x ", c);
//     switch (mState) {
//     case 0:
//       if (c == 0xff)
//         mState++;
//       break;
//     case 1:
//     case 2:
//       if (mState == 1)
//         array_len = 8;
//       if (mState == 2)
//         array_len = 2;
//       if (mNum < array_len) {
//         mArray[mNum++] = c;
//       }
//       if (mNum >= array_len) {
//         if (mState == 2) {
//           mKey = mArray[1] & 0xf0;
//           mKey = 0xc0 | (mArray[1] & 0x0f);
//           mArray[1] = (mArray[1] & 0xf0);
//         }
//         for (idx = 0; idx < array_len; idx++) {
//           Serial1.write(mArray[idx]);
//         } 
//         DBG("\n\rSerial1 out:");
//         for (idx = 0; idx < array_len; idx++) {
//           DBG("%02x ", mArray[idx]);
//         } 
//         DBG("\n\r");
//         mState++;
//         mNum = 0;
//       }
//       break;
//     case 3:
//     case 4:
//     case 5:
//     case 6:
//     case 7:
//     case 8:
//     case 10:
//     case 12:
//       mArray[mNum] = c ^ mKey;
//       if (mArray[mNum] == 0x77) {
//         mState++;
//         mNum = 0;
//       } else
//         mNum++;
//       break;
//     }
//   }
//   if (flag) {
//     DBG("\n\r");
//   }
//   if (mState == 9 || mState == 11 || mState == 13) {
//     for (idx = 0; idx < sizeof(array2)/sizeof(array2[0]); idx++) {
//       c = array2[idx] ^ mKey;
//       Serial1.write(c);
//     }
//     DBG("\n\rSerial1 out:");
//     for (idx = 0; idx < sizeof(array2)/sizeof(array2[0]); idx++) {
//       c = array2[idx] ^ mKey;
//       DBG("%02x ", c);
//     }
//     DBG("\n\r");
//     mState++;
//     mNum = 0;
//     if (mState == 14)
//       array1[1] = 0x6b;    
//   } else if (mState == 3 || mState == 4 || mState == 14) {
//     for (idx = 0; idx < sizeof(array1)/sizeof(array1[0]); idx++) {
//       c = array1[idx] ^ mKey;
//       Serial1.write(c);
//     }
//     DBG("\n\rSerial1 out:");
//     for (idx = 0; idx < sizeof(array1)/sizeof(array1[0]); idx++) {
//       c = array1[idx] ^ mKey;
//       DBG("%02x ", c);
//     }
//     DBG("\n\r");
//     delay(200);
//   }
// }

void loop()
{
  artisan_service();
  kaleido_service();
  ctrl_service();
  //snipper();
  delay(20);
}
