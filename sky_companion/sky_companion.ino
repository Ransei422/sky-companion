// Sky Companion for the LilyGo T-Deck
// ===================================
// A pocket guide for observing nights: what is up, how dark it gets, the weather, messages to other
// observers over LoRa, and a view on a ZWO Seestar telescope.
//
// At every start it asks how to connect:
//   Full     home Wi-Fi: weather, clock, and a Seestar on the same network
//   Seestar  the telescope's own Wi-Fi, no internet
//   Offgrid  Wi-Fi off, saves battery. LoRa works in all three
//
// To build it: Arduino IDE with the "esp32" boards by Espressif, board "LilyGo T-Deck", and from the Library
// Manager RadioLib 8, ArduinoJson 7, Adafruit GFX Library, Adafruit ST7735 and ST7789 Library
//
// Files on the SD card
//   /targets.csv      one target per line: name,ra_hours,dec_degrees,faint (0 or 1)
//   /info/<id>.txt    "Label: value" lines about a target, <id> is for example M42, Sh2-155 or Abell21
//   /info/<id>.jpg    its picture, a baseline JPEG (or a 24-bit .bmp of up to 134 x 140 pixels)
//   /favorites.txt    written by the app
//   /log.csv          written by the app
//
// Keys
//   1 to 6 screens   a d next screen   w s up and down   Enter select   Backspace back   space search
//   n night mode     t set the clock   f next list       b favourite    l log entry      r refresh, share sky
//   q quick message  m own message     i night score     hold the trackball: display off and on
//
// How this file is organised
//   1 Hardware, names, types, settings, shared state      7 Input: keyboard, touch, trackball
//   2 Time and astronomy                                  8 Questions and lists on the screen
//   3 Files: settings in flash, targets on the SD card    9 Alerts: sounds, pop-ups, alarms
//   4 Ranking the targets for tonight                    10 LoRa radio and mesh messages
//   5 Drawing helpers, status bar and tabs               11 Wi-Fi and the Seestar
//   6 Weather, and the six screens                       12 Setup actions, modes, setup() and loop()
//
// Good to know before changing something
//   - Every screen draws into "canvas" and showCanvas() copies it to the display, so nothing flickers.
//   - A new setting needs: a field in Settings, a line in saveSettings() and loadSettings(), an id in
//     SettingId with its name in SETTING_NAME, a place in SETUP_ROW, and a case in openSetting().
//   - stampNow() is millis() but never 0, because 0 means "has not happened yet" in this file.
//   - Never connect to the camera of the Seestar: that stops a running stack.

#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <ESP_I2S.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <RadioLib.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <esp32s3/rom/tjpgd.h>  // JPEG decoder that is built into the chip
#include <sys/time.h>
#include <time.h>
#include <math.h>

// =====================================================================================================
// 1  HARDWARE, NAMES, TYPES, SETTINGS, SHARED STATE, COLOURS
// =====================================================================================================

// ---- T-Deck pins ----
const int PIN_POWER = 10;  // switches on everything around the chip
const int PIN_I2C_SDA = 18, PIN_I2C_SCL = 8;
const int PIN_SPI_SCK = 40, PIN_SPI_MISO = 38, PIN_SPI_MOSI = 41;
const int PIN_DISPLAY_CS = 12, PIN_DISPLAY_DC = 11, PIN_BACKLIGHT = 42;
const int PIN_SD_CS = 39;
const int PIN_RADIO_CS = 9, PIN_RADIO_DIO1 = 45, PIN_RADIO_RESET = 17, PIN_RADIO_BUSY = 13;
const int PIN_BALL_UP = 3, PIN_BALL_DOWN = 15, PIN_BALL_LEFT = 1, PIN_BALL_RIGHT = 2, PIN_BALL_CLICK = 0;
const int PIN_BATTERY = 4;
const int PIN_SPEAKER_BCLK = 7, PIN_SPEAKER_WS = 5, PIN_SPEAKER_DATA = 6;
const int PIN_GPS_RX = 44, PIN_GPS_TX = 43;  // Grove port, or the GPS inside a T-Deck Plus
const int KEYBOARD_ADDRESS = 0x55;           // on the I2C bus

Adafruit_ST7789 tft(&SPI, PIN_DISPLAY_CS, PIN_DISPLAY_DC, -1);
SX1262 radio = new Module(PIN_RADIO_CS, PIN_RADIO_DIO1, PIN_RADIO_RESET, PIN_RADIO_BUSY, SPI);

// ---- names for numbers ----
enum { SCREEN_TONIGHT = 1, SCREEN_TARGETS, SCREEN_SKY, SCREEN_MESH, SCREEN_SETUP, SCREEN_SCOPE };

enum { DETAIL_CHART, DETAIL_FACTS, DETAIL_PICTURE };  // pages of an opened target

enum { POWER_OFF, POWER_DIM, POWER_ON };  // screenPower

enum { MODE_FULL, MODE_SEESTAR, MODE_OFFGRID };  // settings.mode

enum { RANK_NIGHT, RANK_NOW, RANK_DUSK };  // targets are ranked for the whole night, now, or dusk

enum { SCROLL_TARGETS, SCROLL_SETUP };  // listScroll[]

enum { GESTURE_NONE, GESTURE_TAP, GESTURE_LEFT, GESTURE_RIGHT, GESTURE_UP, GESTURE_DOWN };

enum { CLOUD, TEMPERATURE, HUMIDITY, WIND, DEW_POINT, WEATHER_VALUES };  // weatherNow[] and readForecast()

enum { NEED_READY, NEED_MISSING, NEED_OPTIONAL, NEED_IN_APP };  // lines on a mode's help page

const char KEY_ENTER = 13, KEY_BACKSPACE = 8;
const time_t CLOCK_VALID = 1700000000;   // an earlier time means that the clock was never set
const double SUNRISE = -0.833;           // altitude of the Sun when its upper edge touches the horizon
const int HOUR = 3600, DAY = 24 * HOUR;  // seconds
const int DEW_RISK_GAP = 3;              // dew is likely when the air is this close to the dew point, in C

// every setting has an id; SETTING_NAME below follows the same order
enum SettingId {
  SET_LOCATION_WIFI,
  SET_LOCATION_GPS,
  SET_LATITUDE,
  SET_LONGITUDE,
  SET_UTC_OFFSET,
  SET_CLOCK,
  SET_MIN_ALTITUDE,
  SET_BRIGHTNESS,
  SET_NIGHT_BRIGHTNESS,
  SET_NIGHT_MODE,
  SET_DIM_AFTER,
  SET_OFF_AFTER,
  SET_HOME_WIFI,
  SET_HOME_PASSWORD,
  SET_CALLSIGN,
  SET_GPS_BAUD,
  SET_LORA_MHZ,
  SET_LORA_TRANSMIT,
  SET_LOG,
  SET_SEESTAR_IP,
  SET_SOUND,
  SET_KEYBOARD_LIGHT,
  SET_SEESTAR_WIFI,
  SET_SEESTAR_PASSWORD,
  SET_MODE,
  SET_MODE_HELP,
  SET_LORA_REGION,
  SET_ALARM,
  SETTING_COUNT
};

const char *SETTING_NAME[] = {
    "Location from Wi-Fi",
    "Location from GPS",
    "Latitude",
    "Longitude",
    "UTC offset",
    "Set clock",
    "Min altitude",
    "Brightness",
    "Night brightness",
    "Night mode",
    "Dim after",
    "Screen off after",
    "Home Wi-Fi",
    "Home password",
    "Callsign",
    "GPS baud",
    "LoRa MHz",
    "LoRa transmit",
    "Observing log",
    "Seestar IP at home",
    "Sound alerts",
    "Keyboard light",
    "Seestar Wi-Fi",
    "Seestar password",
    "Mode",
    "Mode help",
    "LoRa region",
    "Dew and cloud alarm",
};
static_assert(sizeof(SETTING_NAME) / sizeof(SETTING_NAME[0]) == SETTING_COUNT, "one name for every setting");

// the Setup screen from top to bottom: a group heading, then its settings
enum { GROUP_PLACE = 100, GROUP_OBSERVING, GROUP_SCREEN, GROUP_WIFI, GROUP_MESH, GROUP_CONNECTION };

const int FIRST_GROUP = GROUP_PLACE;  // ids from here on are headings
const char *GROUP_NAME[] = {"LOCATION AND TIME",   "OBSERVING",  "SCREEN AND SOUND",
                            "WI-FI AND TELESCOPE", "MESH RADIO", "CONNECTION"};
// clang-format off
const uint8_t SETUP_ROW[] = {
    GROUP_CONNECTION, SET_MODE, SET_MODE_HELP,
    GROUP_PLACE, SET_LOCATION_WIFI, SET_LOCATION_GPS, SET_GPS_BAUD, SET_LATITUDE, SET_LONGITUDE, SET_UTC_OFFSET, SET_CLOCK,
    GROUP_OBSERVING, SET_MIN_ALTITUDE, SET_ALARM, SET_LOG,
    GROUP_SCREEN, SET_BRIGHTNESS, SET_NIGHT_BRIGHTNESS, SET_NIGHT_MODE, SET_KEYBOARD_LIGHT, SET_DIM_AFTER, SET_OFF_AFTER, SET_SOUND,
    GROUP_WIFI, SET_HOME_WIFI, SET_HOME_PASSWORD, SET_SEESTAR_WIFI, SET_SEESTAR_PASSWORD, SET_SEESTAR_IP,
    GROUP_MESH, SET_CALLSIGN, SET_LORA_REGION, SET_LORA_MHZ, SET_LORA_TRANSMIT,
};
// clang-format on
const int SETUP_ROWS = sizeof(SETUP_ROW);

const char *MODE_NAME[] = {"Full", "Seestar", "Offgrid"};
const char TAB_ORDER[] = "123465";  // tabs from left to right: Scope (6) comes before Setup (5)

// ---- types ----
// They are all up here because Arduino declares every function before the first one in this file.
struct Target {
  char name[32];
  float ra, dec;  // degrees
  bool faint;
  float goodHours;     // hours above the minimum altitude tonight
  float moonDistance;  // degrees from the Moon when the target is highest
  uint64_t goodMask;   // the night in 48 parts, a bit for each part in which it is high enough
  bool favourite;
  uint8_t planet;  // 0 = not a planet, 1 Mercury .. 8 Neptune
  bool wasUp;      // for the "is up now" message of favourites
};

struct Choice {  // one big card on a question screen
  const char *name;
  String line1, line2;
};

struct Need {  // one line on a mode's help page
  const char *name;
  String value, hint;
  int state;      // NEED_READY and so on
  int settingId;  // the setting that a tap opens, or one of the two below
};

const int NEED_ASKS_PLACE = 50, NEED_NOT_HERE = -1;

struct ListRow {  // one line of a pick list
  String name, value;
  int signal;    // Wi-Fi strength, 0 to 4 bars, or -1 for none
  bool current;  // gets a tick
};

struct MeshMessage {
  String sender, text;
  int rssi = 0;
  time_t time = 0;
  // only for my own messages
  uint16_t tag = 0;
  uint32_t sentAt = 0;
  String receivedBy;
};

struct Peer {  // an observer heard over LoRa
  char name[11];
  bool hasSky, hasSensor;  // which of the readings are known
  int cloud, score, dew, rssi;
  float temperature, sensorTemperature;
  time_t time;
};

struct Reply {  // "I heard you", waiting for its moment
  uint16_t tag;
  int rssi, attempts;
  uint32_t dueAt;  // 0 = free
};

struct Region {
  const char *name;
  float bandFrom, bandTo, channel;  // MHz
  int8_t maxDbm;
  uint8_t dutyPercent;  // share of the time you may send
};

const int NIGHT_STEP = 600;  // seconds

struct NightTable {  // Sun and Moon altitude every 10 minutes from noon to noon, 145 values and a spare one
  time_t noon = 0;
  double latitude = 0, longitude = 0;
  float sun[146], moon[146];
  float darkLimit = -18;  // Sun altitude that counts as dark tonight
};

const int FORECAST_HOURS = 72;

struct Forecast {  // also kept in flash, so it is still there offgrid
  int64_t loadedAt = 0, firstHour = 0;
  double latitude = 0, longitude = 0;
  int32_t hours = 0;
  uint8_t cloud[FORECAST_HOURS], humidity[FORECAST_HOURS];
  int16_t temperature[FORECAST_HOURS], wind[FORECAST_HOURS], dewPoint[FORECAST_HOURS];  // in tenths
};

struct SeestarState {
  bool connected = false;
  float sensorTemperature = 0;
  int filter = -1;
  long focusPosition = -1;
  String status = "Looking...";
  String helpHeading;  // when set, the Scope page explains how to switch on Alpaca
};

struct KnownNetwork {
  String name, password;
};

struct Input {  // what the person did, for questions and lists
  int x, y, gesture;
  char typed, roll;  // a key, and a move of the trackball: w up, s down, a left, d right
  bool clicked;      // the trackball was pressed and let go
  bool used;         // any of these
};

struct JpegJob {
  File file;
  int left, top;
};

// ---- tables that are easy to extend ----
const char *QUICK_TEXT[] = {
    // quick messages, up to 40 characters each
    "Clear sky here!",
    "Clouding over",
    "Clear again",
    "Dew forming",
    "Getting windy",
    "Great seeing right now",
    "Setting up",
    "Imaging, all good",
    "Break, back in 15 min",
    "Range test",
    "Anyone awake?",
    "Yes",
    "No",
    "Thanks!",
    "I need a hand, please come",
    "Packing up, good night",
};
const int QUICK_COUNT = sizeof(QUICK_TEXT) / sizeof(QUICK_TEXT[0]);

// Bands and power limits as in the Meshtastic firmware. The channels keep clear of its default one where the
// band has room. Columns: name, band from and to in MHz, channel in MHz, dBm allowed, percent of the time
const Region REGION[] = {
    {"Radio off", 0, 0, 0, 10, 100},
    {"North America", 902, 928, 915, 30, 100},
    {"Europe 868", 869.4, 869.65, 869.4625, 27, 10},
    {"Europe 433", 433.05, 434, 433.3, 10, 10},
    {"Japan", 920.5, 923.5, 921.4, 13, 100},
    {"Australia, NZ", 915, 928, 917, 30, 100},
    {"Korea", 920, 923, 922.1, 23, 100},
    {"Taiwan", 920, 925, 922, 27, 100},
    {"China", 470, 510, 490, 19, 100},
    {"India", 865, 867, 866.5, 30, 100},
    {"Russia", 868.7, 869.2, 868.8, 20, 100},
    {"Thailand", 920, 925, 921.4, 27, 10},
    {"Singapore", 917, 925, 921.4, 20, 100},
    {"Malaysia", 919, 924, 920.8, 27, 100},
    {"Philippines", 915, 918, 916, 24, 100},
    {"Brazil", 902, 907.5, 905.5, 30, 100},
};
const int REGION_COUNT = sizeof(REGION) / sizeof(REGION[0]);
static_assert(QUICK_COUNT + 2 <= 24 && REGION_COUNT <= 24, "these lists have to fit into pickRow[]");

// ---- settings: changed on the Setup screen, stored in flash by saveSettings() ----
struct Settings {
  String homeSsid, homePassword;
  String callsign = "observer";
  double latitude = 999, longitude = 0;  // above 90 = no location yet
  double utcOffset = 9;                  // hours
  double minAltitude = 30;               // degrees above the horizon that count as observable
  float loraMhz = 0;                     // 0 = radio off
  bool loraTransmit = false;
  int brightness = 16, nightBrightness = 4;  // 1 to 16
  int dimMinutes = 2, offMinutes = 5;        // 0 = never
  long gpsBaud = 9600;
  String seestarAddress;  // on the home network, empty = search for it
  bool soundOn = true;
  bool keyboardLightOn = false;
  int mode = MODE_FULL;
  String seestarSsid;  // empty = the strongest one around
  String seestarPassword = "12345678";
  int loraRegion = 0;  // index in REGION
  bool alarmOn = true;
} settings;

bool nightMode = false;  // red display, stored too

// ---- shared state: what is on the screen ----
int screen = SCREEN_TONIGHT;
GFXcanvas16 *canvas;  // the picture that is being drawn
uint32_t lastDraw = 0;
int screenPower = POWER_ON;
bool blank = false;        // display switched off by hand
uint32_t lastInputAt = 0;  // for dimming and switching off
bool showScoreCard = false;
String toast;  // short message at the bottom
uint32_t toastUntil = 0;
String alarmText;  // weather and battery alarms: a panel that stays until a key or tap
int alarmReminders = 0;
bool modeChosen = false;    // false until the mode question at the start is answered
bool askCancelled = false;  // the last question was left without an answer

// ---- shared state: touch and scrolling ----
uint8_t touchAddress = 0;  // of the GT911 touch chip, 0 = not found
bool fingerDown = false;
int touchStartX, touchStartY, touchNowX, touchNowY;
bool dragging = false;         // the finger is scrolling a list
bool scrollCaught = false;     // this touch stopped a coasting list
float scrollSpeed = 0;         // pixels per step while a list coasts
float listScroll[2] = {0, 0};  // pixels, for Targets and Setup
int setupSelected = 1;         // row on the Setup screen

// ---- shared state: targets ----
const int MAX_TARGETS = 400;
Target *targets;
int targetCount = 0;
int ranked[MAX_TARGETS], rankedCount = 0;  // indexes of targets[], best first
int shown[MAX_TARGETS], shownCount = 0;    // the same after the search
int selectedRow = 0;                       // in shown[]
String searchText;
bool searchTyping = false;
bool planetOnly = false, faintOnly = false, favOnly = false;  // which list is shown
bool showDetail = false;                                      // a target is open
int detailPage = DETAIL_CHART;
int lastOpened = -1;  // target whose page was opened last, -1 = none
int rankMode = RANK_NIGHT;
uint32_t rankedAt = 0;       // 0 = rank again
time_t darkFrom, darkUntil;  // the night that the targets are ranked for
uint64_t moonUpMask;         // like Target.goodMask, for the Moon
bool sdReady = false;
NightTable nightTab;

// ---- shared state: weather ----
Forecast forecast;
bool weatherKnown = false;   // the forecast covers this moment and place
bool weatherFailed = false;  // the last try to load one
uint32_t weatherTriedAt = 0;
int forecastDistanceKm = 0;        // from here to the place it was made for
float weatherNow[WEATHER_VALUES];  // at this moment
int averageCloud = 0;              // over the dark hours, set by nightScore()
String weatherNote = "It loads by itself once Wi-Fi is connected. Tap or press r to try now.";
String locationError;

// ---- shared state: LoRa ----
bool loraReady = false;
volatile bool radioEvent = false;  // set by the radio: a packet arrived, or sending is done
MeshMessage inbox[8];              // newest first
Peer peers[3] = {};
Reply replies[4] = {};
bool replying = false;  // a reply is on the air
uint32_t replySentAt = 0;
uint32_t hearingSince = 0;  // when the packet that is arriving now was noticed, 0 = nothing arriving
uint32_t lastTx = 0;
const uint32_t ANSWER_WAIT_MS = 20000;  // longest time an answer can take
uint32_t answerDeadline = 0;            // until when my last message waits for answers
bool unreadMessage = false;
String meshNote;  // line at the bottom of the Mesh screen

// ---- shared state: Wi-Fi and the Seestar ----
uint32_t wifiTriedAt = 0;
int wifiAttempts = 0;
bool wifiWasUp = false;
bool seestarScanning = false;  // looking for its hotspot in the background
String foundSeestar;           // strongest hotspot around, when no name is set
SeestarState seestar;
uint32_t seestarReadAt = 0;
String seestarHost;  // address and port
int alpacaTransaction = 0, alpacaError = 0, httpCode = 0;
bool connectionRefused = false;  // the telescope is there but nothing listens on that port
KnownNetwork knownNetwork[6];    // newest first

// ---- shared state: the list that askFromList() shows ----
ListRow pickRow[24];
int pickCount = 0;
String pickAside, pickEmptyText;
bool pickForSeestar = false, pickScanning = false;
int pickScanIndex[24];  // number of a row in the Wi-Fi scan, -1 = automatic

// ---- colours (RGB565), sizes and fonts ----
const uint16_t BLACK = 0, WHITE = 0xFFFF, RED = 0xF9A6, ORANGE = 0xFC60, YELLOW = 0xFE60, GREEN = 0x4E69;
const uint16_t ACCENT = 0x5D9F;
const uint16_t TEXT_DIM = 0xAD75;    // secondary text
const uint16_t TEXT_FAINT = 0x6B4D;  // hints and inactive things
const uint16_t TAB_TEXT = 0x8C71;
const uint16_t CARD_FILL = 0x0862, CARD_EDGE = 0x2965;
const uint16_t ROW_PICKED = 0x118C;     // selected row
const uint16_t BAR_ON_PICKED = 0x3A2D;  // empty part of the bar in a selected row
const uint16_t TAB_ACTIVE = 0x22B3;     // also behind short messages
const uint16_t ALARM_FILL = 0x4060;
const uint16_t GRID = 0x4A69;  // dotted lines in charts, switched-off buttons
const uint16_t BATTERY_GOOD = 0x1C66, BATTERY_LOW = 0xB8E3;
const uint16_t SKY_TWILIGHT = 0x2A4B, SKY_NAUTICAL = 0x1127;  // behind the altitude chart
const uint16_t GOOD_FILL = 0x0140;                            // under the curve while a target is well placed
const uint16_t DARK_HOURS = 0x0909;                           // behind the cloud chart
const uint16_t HILLS = 0x08A5;                                // on the start picture
const uint16_t MOON_LIT = 0xEF5B, MOON_LIT_SPOT = 0xBDD5, MOON_DARK = 0x31A6, MOON_DARK_SPOT = 0x2104;
const uint16_t TWILIGHT[] = {ACCENT, 0x3B7A, 0x2235, 0x19AB,
                             0x08A5};  // day, civil, nautical, astronomical, dark

const int TAB_Y = 215;                       // top of the tab bar
const int ROW_H = 27;                        // height of a list row
const int CHART_BOTTOM = 156;                // horizon line of the altitude chart, 96 pixels up to the zenith
const int PICTURE_W = 134, PICTURE_H = 140;  // room for a picture

const GFXfont *FONT_BIG = &FreeSansBold18pt7b, *FONT_HEAD = &FreeSansBold12pt7b;
const GFXfont *FONT_BOLD = &FreeSansBold9pt7b, *FONT_BODY = &FreeSans9pt7b;
extern const GFXfont FONT_LABEL;  // small text, stored at the end of this file, "\x7f" is its degree sign

// =====================================================================================================
// 2  TIME AND ASTRONOMY
// =====================================================================================================

// the time in ms, never 0, because 0 means "not yet"
uint32_t stampNow() {
  uint32_t now = millis();
  return now ? now : 1;
}

// ---- clock and texts for times ----
// a location has been set
bool placeKnown() { return settings.latitude <= 90; }

// local time is this many seconds ahead of UTC
long utcOffsetSeconds() { return settings.utcOffset * HOUR; }

bool clockOK() { return time(nullptr) > CLOCK_VALID; }

String hourMinute(time_t t) {
  if (!t) return "--:--";
  t += utcOffsetSeconds();
  struct tm local;
  gmtime_r(&t, &local);
  char text[6];
  strftime(text, 6, "%H:%M", &local);
  return text;
}

// for moments before the clock was set
String stampText(time_t t) { return t > CLOCK_VALID ? hourMinute(t) : String("--:--"); }

// "Mon 18:00", local
String weekdayTime(time_t t) {
  t += utcOffsetSeconds();
  struct tm local;
  gmtime_r(&t, &local);
  char text[12];
  strftime(text, 12, "%a %H:%M", &local);
  return text;
}

// "7h 18m"
String durationText(long seconds) {
  int minutes = seconds / 60;
  return (minutes >= 60 ? String(minutes / 60) + "h " : String()) + String(minutes % 60) + "m";
}

// ---- positions on the sky, all angles in degrees ----
const double DEG = M_PI / 180;  // sin(x * DEG) for degrees, asin(x) / DEG gives degrees

double daysSinceJ2000(time_t t) { return t / (double)DAY - 10957.5; }

// in radians, for quick altitude sums
float siderealTime(time_t t) {
  return fmod(280.46061837 + 360.98564736629 * daysSinceJ2000(t) + settings.longitude, 360.0) * DEG;
}

void eclipticToEquatorial(double longitude, double latitude, double &ra, double &dec) {
  double tilt = 23.439 * DEG;
  longitude *= DEG;
  latitude *= DEG;
  ra = atan2(sin(longitude) * cos(tilt) - tan(latitude) * sin(tilt), cos(longitude)) / DEG;
  dec = asin(sin(latitude) * cos(tilt) + cos(latitude) * sin(tilt) * sin(longitude)) / DEG;
}

double sunLongitude(double day) {
  double anomaly = (357.528 + 0.9856003 * day) * DEG;
  return 280.46 + 0.9856474 * day + 1.915 * sin(anomaly) + 0.02 * sin(2 * anomaly);
}

void sunPosition(time_t t, double &ra, double &dec) {
  eclipticToEquatorial(sunLongitude(daysSinceJ2000(t)), 0, ra, dec);
}

// Astronomical Almanac short series, good to about 0.3 degrees
double moonLongitude(double day) {
  double century = day / 36525;
  return 218.32 + 481267.881 * century + 6.29 * sin((135.0 + 477198.87 * century) * DEG) -
         1.27 * sin((259.3 - 413335.36 * century) * DEG) + 0.66 * sin((235.7 + 890534.22 * century) * DEG) +
         0.21 * sin((269.9 + 954397.74 * century) * DEG) - 0.19 * sin((357.5 + 35999.05 * century) * DEG) -
         0.11 * sin((186.5 + 966404.03 * century) * DEG);
}

// returns which part of the Moon is lit, 0 to 1
double moonPosition(time_t t, double &ra, double &dec) {
  double day = daysSinceJ2000(t), century = day / 36525, longitude = moonLongitude(day);
  double latitude = 5.13 * sin((93.3 + 483202.02 * century) * DEG) +
                    0.28 * sin((228.2 + 960400.89 * century) * DEG) -
                    0.28 * sin((318.3 + 6003.15 * century) * DEG) -
                    0.17 * sin((217.6 - 407332.21 * century) * DEG);
  eclipticToEquatorial(longitude, latitude, ra, dec);
  return (1 - cos(latitude * DEG) * cos((longitude - sunLongitude(day)) * DEG)) / 2;
}

// height above the horizon, and the compass direction when asked for
double altitudeOf(time_t t, double ra, double dec, double *azimuth = nullptr) {
  double hourAngle = (280.46061837 + 360.98564736629 * daysSinceJ2000(t) + settings.longitude - ra) * DEG,
         latitude = settings.latitude * DEG, declination = dec * DEG;
  double altitude = asin(sin(latitude) * sin(declination) +
                         cos(latitude) * cos(declination) * cos(hourAngle));
  if (azimuth) {
    *azimuth = fmod(
        atan2(sin(hourAngle), cos(hourAngle) * sin(latitude) - tan(declination) * cos(latitude)) / DEG + 540,
        360);
  }
  return altitude / DEG;
}

double angleBetween(double ra1, double dec1, double ra2, double dec2) {
  double cosine = sin(dec1 * DEG) * sin(dec2 * DEG) +
                  cos(dec1 * DEG) * cos(dec2 * DEG) * cos((ra1 - ra2) * DEG);
  return acos(constrain(cosine, -1.0, 1.0)) / DEG;
}

const char *compassPoint(double azimuth) {
  const char *NAME[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  return NAME[(int)((azimuth + 22.5) / 45) % 8];
}

// ---- planets: JPL mean orbital elements (1800-2050), good to a few arcminutes ----
// clang-format off
// axis, eccentricity, inclination, mean longitude, perihelion, node; then their change per century
const double PLANET_ORBIT[8][12] = {
  {0.38709927,0.20563593,7.00497902,252.25032350,77.45779628,48.33076593, 0.00000037,0.00001906,-0.00594749,149472.67411175,0.16047689,-0.12534081},
  {0.72333566,0.00677672,3.39467605,181.97909950,131.60246718,76.67984255, 0.00000390,-0.00004107,-0.00078890,58517.81538729,0.00268329,-0.27769418},
  {1.00000261,0.01671123,-0.00001531,100.46457166,102.93768193,0, 0.00000562,-0.00004392,-0.01294668,35999.37244981,0.32327364,0},
  {1.52371034,0.09339410,1.84969142,-4.55343205,-23.94362959,49.55953891, 0.00001847,0.00007882,-0.00813131,19140.30268499,0.44441088,-0.29257343},
  {5.20288700,0.04838624,1.30439695,34.39644051,14.72847983,100.47390909, -0.00011607,-0.00013253,-0.00183714,3034.74612775,0.21252668,0.20469106},
  {9.53667594,0.05386179,2.48599187,49.95424423,92.59887831,113.66242448, -0.00125060,-0.00050991,0.00193609,1222.49362201,-0.41897216,-0.28867794},
  {19.18916464,0.04725744,0.77263783,313.23810451,170.95427630,74.01692503, -0.00196176,-0.00004397,-0.00242939,428.48202785,0.40805281,0.04240589},
  {30.06992276,0.00859048,1.77004347,-55.12002969,44.96476227,131.78422574, 0.00026291,0.00005105,0.00035372,218.45945325,-0.32241464,-0.00508664}};
// clang-format on

const int EARTH = 2;  // row in PLANET_ORBIT

// planet = row in PLANET_ORBIT
void planetAroundSun(int planet, double century, double *position) {
  const double *orbit = PLANET_ORBIT[planet];
  double axis = orbit[0] + orbit[6] * century, eccentricity = orbit[1] + orbit[7] * century,
         inclination = (orbit[2] + orbit[8] * century) * DEG, meanLongitude = orbit[3] + orbit[9] * century,
         perihelion = orbit[4] + orbit[10] * century, node = (orbit[5] + orbit[11] * century) * DEG,
         meanAnomaly = fmod(meanLongitude - perihelion, 360.0) * DEG, eccentricAnomaly = meanAnomaly;
  for (int i = 0; i < 6; i++) {
    eccentricAnomaly -= (eccentricAnomaly - eccentricity * sin(eccentricAnomaly) - meanAnomaly) /
                        (1 - eccentricity * cos(eccentricAnomaly));
  }
  double x = axis * (cos(eccentricAnomaly) - eccentricity),
         y = axis * sqrt(1 - eccentricity * eccentricity) * sin(eccentricAnomaly),
         argument = perihelion * DEG - node;
  position[0] = (cos(argument) * cos(node) - sin(argument) * sin(node) * cos(inclination)) * x +
                (-sin(argument) * cos(node) - cos(argument) * sin(node) * cos(inclination)) * y;
  position[1] = (cos(argument) * sin(node) + sin(argument) * cos(node) * cos(inclination)) * x +
                (-sin(argument) * sin(node) + cos(argument) * cos(node) * cos(inclination)) * y;
  position[2] = sin(argument) * sin(inclination) * x + cos(argument) * sin(inclination) * y;
}

void planetPosition(int planet, time_t t, double &ra, double &dec) {
  double century = daysSinceJ2000(t) / 36525, body[3], earth[3], tilt = 23.43928 * DEG;
  planetAroundSun(planet, century, body);
  planetAroundSun(EARTH, century, earth);
  double x = body[0] - earth[0], y = body[1] - earth[1], z = body[2] - earth[2];
  double yEquator = y * cos(tilt) - z * sin(tilt), zEquator = y * sin(tilt) + z * cos(tilt);
  ra = fmod(atan2(yEquator, x) / DEG + 360, 360);
  dec = atan2(zEquator, sqrt(x * x + yEquator * yEquator)) / DEG;
}

// ---- the night table: Sun and Moon altitude, worked out once per night and then only read back ----
// local noon that opens the current night; once the sun is up, the coming night
time_t nightStart() {
  long offset = utcOffsetSeconds();
  time_t now = time(nullptr);
  time_t noon = ((now + offset - DAY / 2) / DAY) * DAY + DAY / 2 - offset;
  if (now - noon > DAY / 2) {
    double ra, dec;
    sunPosition(now, ra, dec);
    if (altitudeOf(now, ra, dec) > SUNRISE) noon += DAY;
  }
  return noon;
}

float tableAltitude(const float *table, time_t t) {
  float slot = constrain((t - nightTab.noon) / (float)NIGHT_STEP, 0.0f, 144.0f);
  int i = slot;
  return table[i] + (table[i + 1] - table[i]) * (slot - i);
}

// moment inside this slot when the Sun or Moon passes the given altitude
time_t tableCrossing(const float *table, int slot, float altitude) {
  return nightTab.noon + NIGHT_STEP * slot +
         (time_t)(NIGHT_STEP * (altitude - table[slot]) / (table[slot + 1] - table[slot]));
}

// fills the table when the night or the place has changed
void updateNightTable() {
  time_t noon = nightStart();
  NightTable &table = nightTab;
  if (table.noon == noon && table.latitude == settings.latitude && table.longitude == settings.longitude) {
    return;
  }
  table.noon = noon;
  table.latitude = settings.latitude;
  table.longitude = settings.longitude;
  double ra, dec;
  for (int slot = 0; slot < 146; slot++) {
    time_t t = noon + slot * NIGHT_STEP;
    sunPosition(t, ra, dec);
    table.sun[slot] = altitudeOf(t, ra, dec);
    moonPosition(t, ra, dec);
    table.moon[slot] = altitudeOf(t, ra, dec);
  }
  // no real darkness in a northern summer: take the best there is
  for (float limit : {-18.0f, -12.0f, -6.0f}) {
    time_t dusk, dawn;
    table.darkLimit = limit;
    sunBelow(limit, dusk, dawn);
    if (dawn - dusk >= HOUR) break;
  }
}

// when the Sun sinks below a limit and when it comes back; 0 = it does not
void sunBelow(double limit, time_t &dusk, time_t &dawn) {
  updateNightTable();
  dusk = dawn = 0;
  const float *sun = nightTab.sun;
  for (int slot = 0; slot < 144; slot++) {
    if (!dusk && sun[slot] < limit) {
      dusk = nightTab.noon;  // polar night: below the limit all day
    }
    if (!dusk && sun[slot + 1] < limit) {
      dusk = tableCrossing(sun, slot, limit);
    } else if (dusk && sun[slot] < limit && sun[slot + 1] >= limit) {
      dawn = tableCrossing(sun, slot, limit);
      return;
    }
  }
  if (dusk) dawn = nightTab.noon + DAY;
}

// "sets 09:43", empty when nothing happens before noon
String nextMoonEvent(time_t now, bool isUp) {
  const float *table = nightTab.moon;
  for (int i = (now - nightTab.noon) / NIGHT_STEP; now >= nightTab.noon && i < 144; i++) {
    if ((table[i + 1] > 0) != isUp) {
      return (isUp ? "sets " : "rises ") + hourMinute(tableCrossing(table, i, 0));
    }
  }
  return "";
}

// =====================================================================================================
// 3  FILES
// =====================================================================================================

// ---- settings in the flash of the board ----
void saveSettings() {
  Preferences prefs;
  if (!prefs.begin("sky", false)) return;
  prefs.putString("ssid", settings.homeSsid);
  prefs.putString("pass", settings.homePassword);
  prefs.putString("name", settings.callsign);
  prefs.putDouble("lat", settings.latitude);
  prefs.putDouble("lon", settings.longitude);
  prefs.putDouble("tz", settings.utcOffset);
  prefs.putDouble("minalt", settings.minAltitude);
  prefs.putFloat("mhz", settings.loraMhz);
  prefs.putBool("tx", settings.loraTransmit);
  prefs.putInt("bri", settings.brightness);
  prefs.putInt("nbri", settings.nightBrightness);
  prefs.putInt("dim", settings.dimMinutes);
  prefs.putInt("off", settings.offMinutes);
  prefs.putLong("gps", settings.gpsBaud);
  prefs.putBool("saved", true);
  prefs.putString("scope", settings.seestarAddress);
  prefs.putBool("snd", settings.soundOn);
  prefs.putBool("keylight", settings.keyboardLightOn);
  prefs.putInt("mode", settings.mode);
  prefs.putInt("region", settings.loraRegion);
  prefs.putBool("alarm", settings.alarmOn);
  prefs.putString("starssid", settings.seestarSsid);
  prefs.putString("starpass", settings.seestarPassword);
  prefs.putBool("night", nightMode);
  prefs.end();
}

// false when nothing was ever saved
bool loadSettings() {
  Preferences prefs;
  if (!prefs.begin("sky", true)) return false;
  bool found = prefs.getBool("saved", false);
  if (found) {
    settings.homeSsid = prefs.getString("ssid", settings.homeSsid);
    settings.homePassword = prefs.getString("pass", settings.homePassword);
    settings.callsign = prefs.getString("name", settings.callsign);
    settings.latitude = prefs.getDouble("lat", settings.latitude);
    settings.longitude = prefs.getDouble("lon", settings.longitude);
    settings.utcOffset = prefs.getDouble("tz", settings.utcOffset);
    settings.minAltitude = prefs.getDouble("minalt", settings.minAltitude);
    settings.loraMhz = prefs.getFloat("mhz", settings.loraMhz);
    settings.loraTransmit = prefs.getBool("tx", settings.loraTransmit);
    settings.brightness = prefs.getInt("bri", settings.brightness);
    settings.nightBrightness = prefs.getInt("nbri", settings.nightBrightness);
    settings.dimMinutes = prefs.getInt("dim", settings.dimMinutes);
    settings.offMinutes = prefs.getInt("off", settings.offMinutes);
    settings.gpsBaud = prefs.getLong("gps", settings.gpsBaud);
    settings.seestarAddress = prefs.getString("scope", "");
    settings.soundOn = prefs.getBool("snd", true);
    settings.keyboardLightOn = prefs.getBool("keylight", false);
    settings.loraRegion = constrain(prefs.getInt("region", 0), 0, REGION_COUNT - 1);
    settings.alarmOn = prefs.getBool("alarm", true);
    settings.mode = constrain(prefs.getInt("mode", MODE_FULL), 0, 2);
    settings.seestarSsid = prefs.getString("starssid", "");
    settings.seestarPassword = prefs.getString("starpass", settings.seestarPassword);
    nightMode = prefs.getBool("night", false);
  }
  prefs.end();
  return found;
}

// one time only: carry over an existing config.txt
void importOldConfig() {
  File file = SD.open("/config.txt");
  if (!file) return;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    int equals = line.indexOf('=');
    if (equals < 1 || line[0] == '#') continue;
    String name = line.substring(0, equals), value = line.substring(equals + 1);
    if (name == "ssid") {
      settings.homeSsid = value;
    } else if (name == "pass") {
      settings.homePassword = value;
    } else if (name == "name") {
      value.replace("|", "/");
      settings.callsign = value.substring(0, 10);
    } else if (name == "lat") {
      settings.latitude = value.toDouble();
    } else if (name == "lon") {
      settings.longitude = value.toDouble();
    } else if (name == "tz") {
      settings.utcOffset = value.toDouble();
    } else if (name == "min_alt") {
      settings.minAltitude = value.toDouble();
    } else if (name == "lora_mhz") {
      settings.loraMhz = value.toFloat();
    } else if (name == "lora_tx") {
      settings.loraTransmit = value.toInt() == 1;
    } else if (name == "bright") {
      settings.brightness = constrain((int)value.toInt(), 1, 16);
    } else if (name == "night_bright") {
      settings.nightBrightness = constrain((int)value.toInt(), 1, 16);
    } else if (name == "dim") {
      settings.dimMinutes = value.toInt();
    } else if (name == "off") {
      settings.offMinutes = value.toInt();
    } else if (name == "gps_baud") {
      settings.gpsBaud = value.toInt();
    }
  }
  file.close();
  saveSettings();
}

// ---- targets and favourites on the SD card ----
// planets go in first, before targets.csv
void addPlanets() {
  targets = (Target *)(psramFound() ? ps_calloc(MAX_TARGETS, sizeof(Target))
                                    : calloc(MAX_TARGETS, sizeof(Target)));
  const char *PLANET_NAME[] = {"Mercury", "Venus", "", "Mars", "Jupiter", "Saturn", "Uranus", "Neptune"};
  for (int i = 0; i < 8 && targets; i++) {
    if (i != EARTH) {
      Target &target = targets[targetCount++];
      strlcpy(target.name, PLANET_NAME[i], sizeof(target.name));
      target.planet = i + 1;
    }
  }
}

void loadTargets() {
  File file = SD.open("/targets.csv");  // name,ra_hours,dec_deg,faint
  if (!file) return;
  if (!targets) {
    targets = (Target *)(psramFound() ? ps_calloc(MAX_TARGETS, sizeof(Target))
                                      : calloc(MAX_TARGETS, sizeof(Target)));
  }
  while (targets && file.available() && targetCount < MAX_TARGETS) {
    String line = file.readStringUntil('\n');
    Target &target = targets[targetCount];
    double ra, dec;
    int faint, comma = line.indexOf(',');
    if (comma < 1 || sscanf(line.c_str() + comma + 1, "%lf,%lf,%d", &ra, &dec, &faint) != 3) continue;
    // long names are shortened, not dropped
    strlcpy(target.name, line.substring(0, comma).c_str(), sizeof(target.name));
    target.ra = ra * 15;
    target.dec = dec;
    target.faint = faint;
    targetCount++;
  }
  file.close();
}

// /favorites.txt: one target name per line
void loadFavourites() {
  File file = SD.open("/favorites.txt");
  while (file && file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    for (int i = 0; i < targetCount; i++) {
      if (line == targets[i].name) targets[i].favourite = true;
    }
  }
  if (file) file.close();
}

void saveFavourites() {
  File file = SD.open("/favorites.txt", FILE_WRITE);
  if (!file) {
    showToast("No SD card: not saved");
    return;
  }
  for (int i = 0; i < targetCount; i++) {
    if (targets[i].favourite) file.println(targets[i].name);
  }
  file.close();
}

// =====================================================================================================
// 4  RANKING THE TARGETS
// =====================================================================================================

// search ignores case and spaces
void applySearch() {
  String wanted = searchText;
  wanted.toLowerCase();
  wanted.replace(" ", "");
  shownCount = 0;
  for (int i = 0; i < rankedCount; i++) {
    String name = targets[ranked[i]].name;
    name.toLowerCase();
    name.replace(" ", "");
    if (!wanted.length() || name.indexOf(wanted) >= 0) shown[shownCount++] = ranked[i];
  }
  selectedRow = 0;
  listScroll[SCROLL_TARGETS] = 0;
}

// 1 = no moonlight; the fuller and closer the Moon, the lower
float moonFactor(float cosDistance, float litFraction) {
  return 1 - litFraction * (1 - acosf(constrain(cosDistance, -1.0f, 1.0f)) / (float)M_PI);
}

// best right now first, then the rest of the night
void rankTargets() {
  // an open target stays open when the clock changes
  int opened = showDetail && shownCount ? shown[selectedRow] : -1;
  time_t dusk, dawn, now = time(nullptr);
  updateNightTable();
  sunBelow(nightTab.darkLimit, dusk, dawn);
  rankedCount = 0;
  darkFrom = dusk;
  darkUntil = dawn;
  moonUpMask = 0;
  rankedAt = stampNow();
  // before dusk, judge at dusk; after the night, or without one, judge the whole night
  time_t reference = !dusk || !dawn || now > dawn ? 0 : now < dusk ? dusk : now;
  rankMode = !reference ? RANK_NIGHT : now < dusk ? RANK_DUSK : RANK_NOW;

  // Sky values shared by all targets: the night in 48 slots, plus the reference time as slot 48
  const int REFERENCE = 48;
  float sidereal[49], moonRa[49], moonDec[49], moonLit[49], moonSinDec[49], moonCosDec[49];
  bool moonUp[49];
  long step = (dawn - dusk) / 48 + 1;
  int slots = dusk && dawn ? (dawn - dusk + step - 1) / step : 0;
  for (int slot = 0; slot <= REFERENCE; slot++) {
    if (slot >= slots && slot < REFERENCE) continue;
    time_t moment = slot < REFERENCE ? dusk + slot * step : reference;
    double ra, dec;
    moonLit[slot] = moonPosition(moment, ra, dec);
    moonRa[slot] = ra;
    moonDec[slot] = dec;
    moonSinDec[slot] = sin(dec * DEG);
    moonCosDec[slot] = cos(dec * DEG);
    moonUp[slot] = altitudeOf(moment, ra, dec) > 0;
    sidereal[slot] = siderealTime(moment);
    if (slot < REFERENCE && moonUp[slot]) {
      moonUpMask |= 1ULL << ((moment - dusk) * 48 / (dawn - dusk));
    }
  }

  // planets move: place them for the middle of the night
  for (int i = 0; i < targetCount; i++) {
    if (targets[i].planet) {
      double ra, dec;
      planetPosition(targets[i].planet - 1, dusk && dawn ? dusk + (dawn - dusk) / 2 : now, ra, dec);
      targets[i].ra = ra;
      targets[i].dec = dec;
    }
  }

  float sinLat = sinf(settings.latitude * DEG), cosLat = cosf(settings.latitude * DEG),
        sinMinAltitude = sinf(settings.minAltitude * DEG);
  static float scoreOf[MAX_TARGETS];
  for (int i = 0; i < targetCount; i++) {
    Target &target = targets[i];
    if ((faintOnly && !target.faint) || (favOnly && !target.favourite) || (planetOnly && !target.planet)) {
      continue;
    }
    float sinDec = sinf(target.dec * DEG), cosDec = cosf(target.dec * DEG), ra = target.ra * DEG,
          highest = -2, score = 0;
    int peakSlot = -1;
    // moonlight hardly matters for planets
    auto moonlight = [&](int slot) {
      if (target.planet || !moonUp[slot]) return 1.0f;
      float cosDistance = sinDec * moonSinDec[slot] +
                          cosDec * moonCosDec[slot] * cosf(ra - moonRa[slot] * (float)DEG);
      return moonFactor(cosDistance, moonLit[slot]);
    };
    target.goodMask = 0;
    target.goodHours = 0;
    target.moonDistance = 180;
    for (int slot = 0; slot < slots; slot++) {
      // sine of the altitude
      float sinAltitude = sinLat * sinDec + cosLat * cosDec * cosf(sidereal[slot] - ra);
      if (sinAltitude > highest) {
        highest = sinAltitude;
        peakSlot = slot;
      }
      if (sinAltitude < sinMinAltitude) continue;
      target.goodMask |= 1ULL << ((slot * step) * 48 / (dawn - dusk));
      target.goodHours += step / (double)HOUR;
      score += moonlight(slot);
    }
    if (peakSlot >= 0) {
      target.moonDistance = angleBetween(target.ra, target.dec, moonRa[peakSlot], moonDec[peakSlot]);
    }
    // no magnitudes in the list, so lean toward Messier objects and away from faint ones
    float weight = target.planet                                        ? 1.3
                   : target.faint                                       ? 0.6
                   : (target.name[0] == 'M' && isdigit(target.name[1])) ? 1.25
                                                                        : 1.0;
    score *= weight;
    // whatever is well placed at the reference time comes before everything else
    if (reference) {
      float sinAltitude = sinLat * sinDec + cosLat * cosDec * cosf(sidereal[REFERENCE] - ra);
      if (sinAltitude >= sinMinAltitude) {
        score = 1000 + asinf(constrain(sinAltitude, -1.0f, 1.0f)) / DEG * weight * moonlight(REFERENCE);
      }
    }
    // sort it into the list
    int place = rankedCount++;
    scoreOf[i] = score;
    while (place && scoreOf[ranked[place - 1]] < score) {
      ranked[place] = ranked[place - 1];
      place--;
    }
    ranked[place] = i;
  }

  applySearch();
  bool stillListed = false;
  for (int i = 0; i < shownCount && opened >= 0; i++) {
    if (shown[i] == opened) {
      stillListed = true;
      selectedRow = i;
      keepRowVisible(listScroll[SCROLL_TARGETS], i);
    }
  }
  if (!stillListed) closeDetail();
}

// =====================================================================================================
// 5  DRAWING HELPERS, STATUS BAR AND TABS
// =====================================================================================================

// ---- display and keyboard light ----
// copies the picture to the display, in shades of red when night mode is on
void showCanvas() {
  uint16_t *pixel = canvas->getBuffer();
  if (nightMode) {
    for (int i = 0; i < 320 * 240; i++) {
      int brightness = ((pixel[i] >> 11) * 2 + ((pixel[i] >> 5) & 63) + (pixel[i] & 31)) / 4;
      pixel[i] = min(brightness, 31) << 11;
    }
  }
  tft.drawRGBBitmap(0, 0, pixel, 320, 240);
}

// 0 to 16; the T-Deck steps one level down with every pulse on the pin
void setBacklight(int wanted) {
  static int level = 0;
  wanted = constrain(wanted, 0, 16);
  if (!wanted) {
    digitalWrite(PIN_BACKLIGHT, LOW);
    delay(3);
    level = 0;
    return;
  }
  if (!level) {
    digitalWrite(PIN_BACKLIGHT, HIGH);
    level = 16;
    delayMicroseconds(30);
  }
  for (int pulses = (level - wanted + 16) % 16; pulses > 0; pulses--) {
    digitalWrite(PIN_BACKLIGHT, LOW);
    digitalWrite(PIN_BACKLIGHT, HIGH);
  }
  level = wanted;
}

// 0 to 255; needs LilyGo keyboard firmware from December 2024 or later
void setKeyboardLight(int duty) {
  // send changes only, so Alt+B on the keyboard still works in between
  static int lastSent = -1;
  if (duty == lastSent) return;
  Wire.beginTransmission(KEYBOARD_ADDRESS);
  Wire.write((uint8_t)0x01);
  Wire.write((uint8_t)duty);
  if (Wire.endTransmission() == 0) lastSent = duty;
}

// screen and keyboard, for the current power state and night mode
void updateLights() {
  int bright = nightMode ? settings.nightBrightness : settings.brightness;
  setBacklight(screenPower == POWER_ON ? bright : screenPower);
  // follows the screen brightness, off when that dims
  setKeyboardLight(screenPower == POWER_ON && settings.keyboardLightOn ? bright * 8 : 0);
}

// ---- text: drawText uses the baseline as y, drawLabel (small text) the top of the letters ----
void drawText(int x, int y, const String &text, uint16_t color = WHITE,
              const GFXfont *font = &FreeSans9pt7b) {
  canvas->setFont(font);
  canvas->setTextColor(color);
  canvas->setCursor(x, y);
  canvas->print(text);
}

int textWidth(const String &text, const GFXfont *font) {
  int16_t x, y;
  uint16_t w, h;
  canvas->setFont(font);
  canvas->getTextBounds(text, 0, 0, &x, &y, &w, &h);
  return w;
}

// shorten text that is too wide
String fitText(String text, int width, const GFXfont *font = &FreeSans9pt7b) {
  if (textWidth(text, font) <= width) return text;
  while (text.length() && textWidth(text + "..", font) > width) {
    text.remove(text.length() - 1);
  }
  text.trim();
  return text + "..";
}

// x = middle of the text
void drawTextCentered(int x, int y, const String &text, uint16_t color, const GFXfont *font) {
  drawText(x - textWidth(text, font) / 2, y, text, color, font);
}

// x = right end of the text
void drawTextRight(int x, int y, const String &text, uint16_t color, const GFXfont *font) {
  drawText(x - textWidth(text, font), y, text, color, font);
}

// number with a degree ring: these fonts have no sign for it
void drawDegrees(int x, int y, const String &text, uint16_t color, const GFXfont *font) {
  drawText(x, y, text, color, font);
  int ringUp = font == FONT_BODY ? 10 : 14, ringX = canvas->getCursorX() + 3;
  canvas->drawCircle(ringX, y - ringUp, 2, color);
  if (font != FONT_BODY) canvas->drawCircle(ringX, y - ringUp, 3, color);
}

void drawLabel(int x, int y, const String &text, uint16_t color = TEXT_DIM) {
  drawText(x, y + 8, text, color, &FONT_LABEL);
}

void drawLabelCentered(int x, int y, const String &text, uint16_t color = TEXT_DIM) {
  drawLabel(x - textWidth(text, &FONT_LABEL) / 2, y, text, color);
}

void drawLabelRight(int x, int y, const String &text, uint16_t color = TEXT_DIM) {
  drawLabel(x - textWidth(text, &FONT_LABEL), y, text, color);
}

// Breaks the text at spaces and new lines and returns the y after the last line. measureOnly draws nothing,
// so with y = 0 and lineHeight = 1 it returns the number of lines
int wrapText(int x, int y, String text, int width, uint16_t color, const GFXfont *font, int lineHeight,
             int bottom, bool measureOnly = false) {
  while (text.length() && y <= bottom) {
    int length = text.indexOf('\n');
    if (length < 0) length = text.length();
    while (length > 1 && textWidth(text.substring(0, length), font) > width) {
      int space = text.lastIndexOf(' ', length - 1);
      length = space > 0 ? space : length - 1;
    }
    if (!measureOnly) drawText(x, y, text.substring(0, length), color, font);
    text = text.substring(length);
    text.trim();
    y += lineHeight;
  }
  return y;
}

// ---- shapes ----
void drawCard(int x, int y, int w, int h, uint16_t edge = CARD_EDGE) {
  canvas->fillRoundRect(x, y, w, h, 7, CARD_FILL);
  canvas->drawRoundRect(x, y, w, h, 7, edge);
}

// background of a list row
void drawRow(int x, int y, int w, int h, bool picked) {
  canvas->fillRoundRect(x, y, w, h, 6, picked ? ROW_PICKED : CARD_FILL);
  if (picked) canvas->drawRoundRect(x, y, w, h, 6, ACCENT);
}

// button at the bottom of a list, where the tabs are otherwise
void drawFooterButton(int x, int w, const String &name, bool picked) {
  canvas->fillRoundRect(x, 216, w, 23, 8, picked ? TAB_ACTIVE : CARD_FILL);
  canvas->drawRoundRect(x, 216, w, 23, 8, picked ? ACCENT : CARD_EDGE);
  drawTextCentered(x + w / 2, 233, name, WHITE, FONT_BODY);
}

// small name above a big value
void drawValueCard(int x, int y, const char *name, const String &value, uint16_t color) {
  drawCard(x, y, 156, 58);
  drawLabel(x + 12, y + 8, name);
  drawText(x + 12, y + 48, value, color, FONT_BIG);
}

// small horizontal bar
void drawMeter(int x, int y, int w, int percent, uint16_t color) {
  canvas->fillRoundRect(x, y, w, 6, 3, CARD_EDGE);
  if (percent > 0) {
    canvas->fillRoundRect(x, y, max(6, w * min(percent, 100) / 100), 6, 3, color);
  }
}

// small capitals with a line to the right edge
void drawHeading(int y, const char *name) {
  drawLabel(6, y, name, ACCENT);
  int x = canvas->getCursorX() + 6;
  canvas->drawFastHLine(x, y + 4, 314 - x, CARD_EDGE);
}

void drawStar(int x, int y, uint16_t color) {
  for (int i = 0; i < 5; i++) {
    float angle = i * 1.2566 - 1.5708;
    canvas->fillTriangle(x + 7 * cosf(angle), y + 7 * sinf(angle), x + 3 * cosf(angle - 0.63),
                         y + 3 * sinf(angle - 0.63), x + 3 * cosf(angle + 0.63), y + 3 * sinf(angle + 0.63),
                         color);
  }
  canvas->fillCircle(x, y, 3, color);
}

// one of four big buttons
void drawButton(int index, const String &name, uint16_t color, bool filled = false) {
  int x = 2 + index * 80;
  canvas->fillRoundRect(x, 27, 76, 29, 8, filled ? color : CARD_FILL);
  canvas->drawRoundRect(x, 27, 76, 29, 8, filled ? color : CARD_EDGE);
  drawTextCentered(x + 38, 46, name, filled ? BLACK : color, FONT_BODY);
}

void drawSignalBars(int x, int y, int bars, uint16_t color) {
  for (int i = 0; i < 4; i++) {
    canvas->fillRect(x + i * 4, y + 9 - i * 3, 3, 3 + i * 3, i < bars ? color : CARD_EDGE);
  }
}

// local even hours, y = top of the numbers
void drawHourMarks(time_t from, time_t until, int left, int width, int top, int gridHeight) {
  long offset = utcOffsetSeconds();
  for (time_t hour = (from + offset) / HOUR * HOUR + HOUR - offset; hour < until; hour += HOUR) {
    int localHour = ((hour + offset) / HOUR) % 24, x = left + (hour - from) * width / (until - from);
    if (localHour % 2) continue;
    for (int gridY = top - 4 - gridHeight; gridY < top - 4; gridY += 4) {
      canvas->drawPixel(x, gridY, GRID);
    }
    drawLabelCentered(x, top, (localHour < 10 ? "0" : "") + String(localHour));
  }
}

// Targets has the search box above its list
int listTop() { return screen == SCREEN_TARGETS ? 54 : 27; }

int listHeight() { return TAB_Y - 1 - listTop(); }

void drawScrollBar(float position, int rows) {
  int visible = listHeight();
  if (rows * ROW_H <= visible) return;
  int barHeight = max(16, visible * visible / (rows * ROW_H));
  canvas->fillRoundRect(316, listTop() + position * (visible - barHeight) / (rows * ROW_H - visible), 3,
                        barHeight, 1, ACCENT);
}

// ---- short messages at the bottom ----
// for 2.5 seconds, without a sound
void showToast(const String &text) {
  toast = text;
  toastUntil = millis() + 2500;
}

// shown while a slow request blocks
void showBusy(const String &text) {
  toast = text;
  toastUntil = millis() + 60000;
  draw();
}

void drawToast() {
  canvas->fillRoundRect(10, 174, 300, 36, 9, TAB_ACTIVE);
  canvas->drawRoundRect(10, 174, 300, 36, 9, ACCENT);
  drawText(22, 197, fitText(toast, 276), WHITE);
}

// stays until a key or tap
void drawAlarm() {
  int height = wrapText(0, 0, alarmText, 270, BLACK, FONT_BODY, 20, 100, true) + 48;
  canvas->fillRoundRect(8, 56, 304, height, 9, ALARM_FILL);
  canvas->drawRoundRect(8, 56, 304, height, 9, ORANGE);
  canvas->drawRoundRect(9, 57, 302, height - 2, 8, ORANGE);
  drawText(22, 78, "Attention", ORANGE, FONT_BOLD);
  wrapText(22, 100, alarmText, 276, WHITE, FONT_BODY, 20, 200);
  drawLabelRight(302, 68, "tap or press a key", WHITE);
}

// ---- status bar and tabs ----
// 13 x 11 pixels, one per screen number
// clang-format off
const uint8_t TAB_ICON[][22] PROGMEM = {
  {15,0,60,0,120,0,120,0,240,0,240,0,248,16,124,112,127,240,63,224,15,128},        // moon
  {2,0,2,0,31,192,48,96,32,32,226,56,32,32,48,96,31,192,2,0,2,0},                  // crosshair
  {0,0,7,128,15,192,15,224,63,240,127,248,255,248,255,248,127,240,0,0,0,0},        // cloud
  {64,16,144,72,167,40,167,40,167,40,146,72,66,16,2,0,2,0,7,0,15,128},             // antenna
  {7,0,55,96,63,224,29,192,120,240,112,112,120,240,29,192,63,224,55,96,7,0},       // gear
  {0,48,1,176,15,176,111,176,111,128,108,0,7,0,7,0,10,128,18,64,34,32}};           // telescope
const uint8_t TENT_ICON[] PROGMEM = {2,0,7,0,7,0,13,128,13,128,24,192,24,192,50,96,55,96,103,48,255,248};     // Offgrid
// clang-format on

// to home or to the telescope
bool wifiLinked() { return settings.mode != MODE_OFFGRID && WiFi.status() == WL_CONNECTED; }

// internet is only behind the home Wi-Fi
bool internetReady() { return settings.mode == MODE_FULL && wifiLinked(); }

int batteryMv = 0;

// averaged, so it does not jump while the radio sends. Factor and curve as in Meshtastic
int batteryPercent() {
  // mV at 0, 10 .. 100 %
  static const int CURVE[] = {3100, 3300, 3420, 3530, 3630, 3720, 3800, 3890, 3990, 4050, 4190};
  static uint32_t readAt = 0;
  static float average = 0;
  if (!readAt || millis() - readAt > 5000) {
    float total = 0;
    for (int i = 0; i < 8; i++) {
      total += analogReadMilliVolts(PIN_BATTERY);
    }
    float fresh = total / 8 * 2.11f;
    average = average > 0 ? average + (fresh - average) * 0.25f : fresh;
    readAt = stampNow();
    batteryMv = average;
  }
  for (int i = 9; i >= 0; i--) {
    if (average >= CURVE[i]) {
      return min(100, i * 10 + (int)((average - CURVE[i]) * 10 / (CURVE[i + 1] - CURVE[i])));
    }
  }
  return 0;
}

// 0 to 4 bars
int wifiStrength(int rssi) { return rssi > -55 ? 4 : rssi > -67 ? 3 : rssi > -78 ? 2 : rssi > -100 ? 1 : 0; }

void drawWifiBars() {
  int bars = wifiLinked() ? wifiStrength(WiFi.RSSI()) : 0;
  drawSignalBars(190, 5, bars, GREEN);
  // a red cross: not connected
  if (!bars && settings.homeSsid.length()) {
    for (int stroke = 0; stroke < 2; stroke++) {
      canvas->drawLine(190 + stroke, 5, 195 + stroke, 10, RED);
      canvas->drawLine(195 + stroke, 5, 190 + stroke, 10, RED);
    }
  }
}

// aside = small text next to the title
void drawStatusBar(const char *head, const String &aside = "") {
  canvas->fillRect(0, 0, 320, 24, BLACK);
  drawText(6, 17, head, WHITE, FONT_BOLD);
  int x = canvas->getCursorX() + 8;
  if (aside.length()) drawLabel(x, 9, fitText(aside, 184 - x, &FONT_LABEL));
  if (modeChosen) {
    if (settings.mode == MODE_OFFGRID) {
      canvas->drawBitmap(192, 6, TENT_ICON, 13, 11, TEXT_DIM);
    } else if (settings.mode == MODE_SEESTAR) {
      canvas->drawBitmap(192, 6, TAB_ICON[SCREEN_SCOPE - 1], 13, 11, wifiLinked() ? GREEN : TEXT_FAINT);
    } else {
      drawWifiBars();
    }
  }
  if (loraReady) drawLabel(211, 9, "LoRa", ACCENT);
  // battery with its percentage inside
  int percent = batteryPercent();
  canvas->fillRoundRect(240, 5, 25, 14, 3, CARD_EDGE);
  canvas->fillRoundRect(240, 5, max(6, percent * 25 / 100), 14, 3, percent > 20 ? BATTERY_GOOD : BATTERY_LOW);
  canvas->fillRect(265, 9, 2, 6, CARD_EDGE);
  drawLabelCentered(252, 8, String(percent), WHITE);
  drawTextRight(315, 17, stampText(time(nullptr)), WHITE, FONT_BODY);
  canvas->drawFastHLine(0, 23, 320, CARD_EDGE);
}

// clears the canvas and draws the status bar
void startPage(const char *head, const String &aside = "") {
  canvas->fillScreen(BLACK);
  drawStatusBar(head, aside);
}

void drawTabs() {
  const char *TAB_NAME[] = {"Tonight", "Targets", "Sky", "Mesh", "Setup", "Scope"};
  canvas->fillRect(0, TAB_Y, 320, 240 - TAB_Y, BLACK);
  canvas->drawFastHLine(0, TAB_Y, 320, CARD_EDGE);
  for (int i = 0; i < 6; i++) {
    int tab = TAB_ORDER[i] - '1', mid = i * 53 + 27;
    bool active = screen == tab + 1;
    uint16_t color = active ? WHITE : TAB_TEXT;
    if (active) canvas->fillRoundRect(mid - 25, TAB_Y + 1, 51, 24, 6, TAB_ACTIVE);
    canvas->drawBitmap(mid - 6, TAB_Y + 3, TAB_ICON[tab], 13, 11, color);
    drawLabelCentered(mid, TAB_Y + 15, TAB_NAME[tab], color);
    if (unreadMessage && tab == SCREEN_MESH - 1) {
      canvas->fillCircle(mid + 12, TAB_Y + 6, 3, RED);
    }
  }
}

// card with a bold line and an explanation
void drawMessageCard(int y, const String &head, const String &body = "") {
  int bottom = wrapText(0, 0, body, 276, BLACK, FONT_BODY, 20, 200, true);
  drawCard(10, y, 300, 40 + bottom);
  drawText(22, y + 26, head, WHITE, FONT_BOLD);
  wrapText(22, y + 48, body, 276, TEXT_DIM, FONT_BODY, 20, TAB_Y);
}

// a page with one message; the first line of the body is its heading
void drawNotePage(const char *head, const String &body) {
  int lineEnd = body.indexOf('\n');
  startPage(head);
  drawMessageCard(66, lineEnd < 0 ? body : body.substring(0, lineEnd),
                  lineEnd < 0 ? String() : body.substring(lineEnd + 1));
}

// =====================================================================================================
// 6  WEATHER, AND THE SIX SCREENS
// =====================================================================================================

void draw() {
  lastDraw = millis();
  updateWeatherNow();
  if (screen == SCREEN_SETUP) {
    drawSettings();
  } else if (screen == SCREEN_SCOPE) {
    drawScope();
  } else if (screen == SCREEN_MESH) {
    drawMesh();  // needs neither a place nor a clock
  } else if (!placeKnown()) {
    drawNotePage("Welcome",
                 String("Where are you?\nTap to open Setup, then ") +
                     (settings.mode == MODE_FULL ? "pick Location from Wi-Fi or GPS."
                                                 : "use the GPS or type your latitude and longitude."));
  } else if (!clockOK()) {
    drawNotePage("No clock", wifiStatusText() + "\nTap or press t to set the time by hand.");
  } else if (screen == SCREEN_TONIGHT) {
    drawTonight();
  } else if (screen == SCREEN_TARGETS) {
    drawTargets();
  } else {
    drawSky();
  }
  drawTabs();
  if (alarmText.length()) drawAlarm();
  if (toast.length()) drawToast();
  showCanvas();
}

void drawSplash() {
  canvas->fillScreen(BLACK);
  for (int i = 0; i < 110; i++) {
    canvas->drawPixel(random(320), random(200), i % 5 ? TEXT_DIM : WHITE);
  }
  // hills
  for (int x = 0; x < 320; x++) {
    int h = 22 + 9 * sinf(x / 37.0f) + 6 * sinf(x / 13.0f + 1);
    canvas->drawFastVLine(x, 240 - h, h, HILLS);
  }
  drawMoon(160, 66, 26, 0.3, true);
  drawTextCentered(160, 134, "Sky Companion", WHITE, FONT_BIG);
  drawTextCentered(160, 160, "look up tonight", ACCENT, FONT_BODY);
  if (!touchAddress) drawLabelCentered(160, 186, "touch not found, use the trackball");
  // backlight on only once there is a picture
  showCanvas();
  updateLights();
  delay(1200);
}

// ---- weather: forecast from open-meteo.com ----
void saveForecast() {
  Preferences prefs;
  if (prefs.begin("skywx", false)) {
    prefs.putBytes("forecast", &forecast, sizeof(forecast));
    prefs.end();
  }
}

void loadForecast() {
  Preferences prefs;
  if (!prefs.begin("skywx", true)) return;
  if (prefs.getBytesLength("forecast") == sizeof(forecast)) {
    prefs.getBytes("forecast", &forecast, sizeof(forecast));
  }
  prefs.end();
  if (forecast.hours < 0 || forecast.hours > FORECAST_HOURS) forecast.hours = 0;
}

// loads a new forecast; the previous one is kept when that fails
bool fetchForecast() {
  weatherFailed = true;
  if (!internetReady()) {
    weatherNote = "No Wi-Fi";
    return false;
  }
  if (!placeKnown()) {
    weatherNote = "No location yet";
    return false;
  }
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.begin(client, "https://api.open-meteo.com/v1/forecast?latitude=" + String(settings.latitude, 3) +
                         "&longitude=" + String(settings.longitude, 3) +
                         "&hourly=cloud_cover,temperature_2m,relative_humidity_2m,wind_speed_10m,dew_point_2m"
                         "&timeformat=unixtime&forecast_hours=" +
                         String(FORECAST_HOURS));
  int code = http.GET();
  JsonDocument reply;
  if (code == 200 && !deserializeJson(reply, http.getString()) && !reply["hourly"]["time"][0].isNull()) {
    JsonObject hourly = reply["hourly"];
    int hours = min((int)hourly["time"].size(), FORECAST_HOURS);
    forecast.firstHour = hourly["time"][0].as<long>();
    forecast.hours = hours;
    forecast.loadedAt = time(nullptr);
    forecast.latitude = settings.latitude;
    forecast.longitude = settings.longitude;
    for (int i = 0; i < hours; i++) {
      forecast.cloud[i] = hourly["cloud_cover"][i].as<int>();
      forecast.humidity[i] = hourly["relative_humidity_2m"][i].as<int>();
      forecast.temperature[i] = lroundf(hourly["temperature_2m"][i].as<float>() * 10);
      forecast.wind[i] = lroundf(hourly["wind_speed_10m"][i].as<float>() * 10);
      forecast.dewPoint[i] = lroundf(hourly["dew_point_2m"][i].as<float>() * 10);
    }
    weatherFailed = false;
    updateWeatherNow();
    saveForecast();
  } else {
    weatherNote = "Weather service error " + String(code);
  }
  http.end();
  return !weatherFailed;
}

// asked for by hand
void refreshForecast() {
  if (settings.mode != MODE_FULL) {
    showToast(settings.mode == MODE_SEESTAR ? "No internet on the Seestar Wi-Fi"
                                            : "Offgrid: new weather needs Full");
    return;
  }
  showBusy("Updating weather...");
  weatherTriedAt = millis();
  bool fresh = fetchForecast();
  showToast(fresh ? String("Weather updated") : weatherNote + (weatherKnown ? ", kept the last one" : ""));
}

time_t forecastEnd() { return forecast.firstHour + forecast.hours * HOUR; }

// the weather at any moment, worked out between the stored hours; false when the forecast does not cover it
bool readForecast(time_t moment, float *values) {
  int hour = moment < forecast.firstHour ? -1 : (moment - forecast.firstHour) / HOUR;
  if (hour < 0 || hour >= forecast.hours) return false;
  int nextHour = min(hour + 1, (int)forecast.hours - 1);
  float part = (moment - forecast.firstHour) % HOUR / (float)HOUR;
  // in the order CLOUD, TEMPERATURE, HUMIDITY, WIND, DEW_POINT
  float here[] = {(float)forecast.cloud[hour], forecast.temperature[hour] / 10.0f,
                  (float)forecast.humidity[hour], forecast.wind[hour] / 10.0f,
                  forecast.dewPoint[hour] / 10.0f};
  float next[] = {(float)forecast.cloud[nextHour], forecast.temperature[nextHour] / 10.0f,
                  (float)forecast.humidity[nextHour], forecast.wind[nextHour] / 10.0f,
                  forecast.dewPoint[nextHour] / 10.0f};
  for (int value = 0; value < WEATHER_VALUES; value++) {
    values[value] = here[value] + (next[value] - here[value]) * part;
  }
  return true;
}

// is there a forecast for here and now, and what does it say?
void updateWeatherNow() {
  forecastDistanceKm =
      forecast.hours && placeKnown()
          ? angleBetween(settings.longitude, settings.latitude, forecast.longitude, forecast.latitude) * 111
          : 0;
  weatherKnown = forecastDistanceKm <= 150 && readForecast(time(nullptr), weatherNow);
}

// why there is nothing to show
String noForecastReason() {
  String why = !forecast.hours ? String()
               : forecastDistanceKm > 150
                   ? "The saved one is for a place " + String(forecastDistanceKm) + " km away.\n"
                   : "The saved one covers " + weekdayTime(forecast.firstHour) + " to " +
                         weekdayTime(forecastEnd()) + ".\n";
  return why + (settings.mode == MODE_FULL
                    ? weatherNote
                    : String("Load one in Full mode before you leave. It is kept for 3 days."));
}

// 0 to 100 from cloud, moon and dew for the coming night, or for what is left of this one; -1 = unknown
int nightScore() {
  int darkHours = 0, cloudSum = 0;
  double ra, dec;
  time_t now = time(nullptr);
  if (!weatherKnown) return -1;
  updateNightTable();
  float limit = max(nightTab.darkLimit, -12.0f);
  // from this hour on
  for (int index = (now - forecast.firstHour) / HOUR; index < forecast.hours; index++) {
    time_t hour = forecast.firstHour + index * HOUR;
    sunPosition(hour, ra, dec);
    if (altitudeOf(hour, ra, dec) < limit) {
      cloudSum += forecast.cloud[index];
      darkHours++;
    } else if (darkHours) {
      break;
    }
  }
  if (!darkHours) return -1;
  averageCloud = cloudSum / darkHours;
  // factors, so that an overcast sky always gives 0
  int score = (100 - cloudSum / darkHours) * (1 - 0.45 * moonPosition(now, ra, dec)) *
              (dewLikely() ? 0.85 : 1.0);
  return constrain(score, 0, 100);
}

// how far the air is above its dew point, in C
float dewGapNow() { return weatherNow[TEMPERATURE] - weatherNow[DEW_POINT]; }

bool dewLikely() { return dewGapNow() < DEW_RISK_GAP; }

uint16_t cloudColour(int percent) { return percent < 20 ? GREEN : percent < 60 ? YELLOW : RED; }

const char *scoreWord(int score) { return score >= 65 ? "GOOD" : score >= 35 ? "FAIR" : "POOR"; }

uint16_t scoreColour(int score) { return score >= 65 ? GREEN : score >= 35 ? YELLOW : RED; }

// ---- Tonight ----
void drawScorePill(int x, int y, int w, int score, const String &text) {
  canvas->fillRoundRect(x, y, w, 23, 11, scoreColour(score));
  drawTextCentered(x + w / 2 - 1, y + 17, text, BLACK, FONT_BOLD);
}

// what the night score is made of
void drawScorePage() {
  int score = nightScore();
  double ra, dec;
  if (score < 0) {
    drawMessageCard(66, weatherKnown ? "No dark hours in the forecast" : "No forecast",
                    weatherKnown ? String() : noForecastReason());
    return;
  }
  int moon = moonPosition(time(nullptr), ra, dec) * 100 + 0.5;
  drawCard(6, 30, 308, 180);
  drawText(20, 72, String(score), scoreColour(score), FONT_BIG);
  drawLabel(canvas->getCursorX() + 6, 63, "of 100");
  drawScorePill(234, 46, 66, score, scoreWord(score));
  const char *name[] = {"Cloud", "Moonlight", "Dew risk"};
  String value[] = {String(averageCloud) + "%", String(moon) + "%", dewLikely() ? "likely" : "low"};
  int level[] = {averageCloud, moon, (int)constrain(100 - dewGapNow() * 12, 4.0f, 100.0f)};
  uint16_t tint[] = {cloudColour(averageCloud), YELLOW, dewLikely() ? RED : GREEN};
  for (int i = 0; i < 3; i++) {
    int y = 106 + i * 28;
    drawText(20, y, name[i], TEXT_DIM);
    drawMeter(120, y - 8, 120, level[i], tint[i]);
    drawTextRight(300, y, value[i], WHITE, FONT_BODY);
  }
  drawLabel(20, 190, "Cloud is the average over the dark hours");
  drawLabelRight(300, 190, "tap: back", TEXT_FAINT);
}

void drawMoon(int cx, int cy, int radius, double lit, bool waxing) {
  // x, y, radius
  static const int8_t SEAS[][3] = {{-8, -10, 7}, {5, -10, 5}, {10, -3, 6}, {18, -9, 3},
                                   {-16, 0, 6},  {-7, 10, 5}, {16, 5, 4}};
  // the Moon stands on its head south of the equator
  int side = settings.latitude < 0 ? -1 : 1;
  for (int y = -radius; y <= radius; y++) {
    int halfWidth = sqrt(radius * radius - y * y), shadowEdge = halfWidth * (1 - 2 * lit);
    for (int x = -halfWidth; x <= halfWidth; x++) {
      bool dark = false;
      for (auto &spot : SEAS) {
        int fromSpotX = x * side - spot[0], fromSpotY = y * side - spot[1];
        dark |= fromSpotX * fromSpotX + fromSpotY * fromSpotY < spot[2] * spot[2];
      }
      bool sunlit = waxing == (side > 0) ? x >= shadowEdge : x <= -shadowEdge;
      canvas->drawPixel(cx + x, cy + y,
                        sunlit ? (dark ? MOON_LIT_SPOT : MOON_LIT) : (dark ? MOON_DARK_SPOT : MOON_DARK));
    }
  }
}

void drawTonight() {
  static const float LIMIT[] = {SUNRISE, -6, -12, -18};
  time_t now = time(nullptr), event[4][2];  // dusk and dawn for each limit
  time_t from, until;
  updateNightTable();
  for (int i = 0; i < 4; i++) {
    sunBelow(LIMIT[i], event[i][0], event[i][1]);
  }
  sunBelow(nightTab.darkLimit, from, until);  // darkest part of the night
  startPage("Tonight", !from         ? String("no darkness")
                       : now < from  ? "dark in " + durationText(from - now)
                       : now < until ? durationText(until - now) + " of dark left"
                                     : String("night is over"));
  if (showScoreCard) {
    drawScorePage();
    return;
  }
  drawText(8, 45,
           (nightTab.darkLimit < -17   ? "Dark "
            : nightTab.darkLimit < -11 ? "Naut "
                                       : "Civil ") +
               hourMinute(from) + " - " + hourMinute(until),
           WHITE, FONT_HEAD);
  int score = nightScore();
  if (score >= 0) {
    drawScorePill(226, 28, 88, score, scoreWord(score) + String(" ") + String(score));
  }

  // the strip: twilight colours from an hour before sunset to an hour after sunrise, the Moon as a yellow
  // line
  from = event[0][0] ? event[0][0] - HOUR : nightTab.noon + 3 * HOUR;
  until = event[0][1] ? event[0][1] + HOUR : nightTab.noon + 21 * HOUR;
  for (int x = 0; x < 304; x++) {
    time_t moment = from + (until - from) * x / 304;
    float sunAltitude = tableAltitude(nightTab.sun, moment);
    canvas->drawFastVLine(8 + x, 56, 22,
                          TWILIGHT[sunAltitude > SUNRISE ? 0
                                   : sunAltitude > -6    ? 1
                                   : sunAltitude > -12   ? 2
                                   : sunAltitude > -18   ? 3
                                                         : 4]);
    if (tableAltitude(nightTab.moon, moment) > 0) canvas->drawFastVLine(8 + x, 80, 3, YELLOW);
  }
  // marker for now
  if (now > from && now < until) {
    int x = 8 + (now - from) * 304 / (until - from);
    canvas->fillRect(x - 1, 54, 2, 30, WHITE);
    canvas->fillTriangle(x - 4, 51, x + 3, 51, x, 55, WHITE);
  }
  drawHourMarks(from, until, 8, 304, 87, 0);

  // table of dusk and dawn
  drawCard(6, 99, 176, 112);
  const char *name[] = {"Sun", "Civil", "Naut", "Astro"};
  drawLabel(82, 104, "dusk");
  drawLabel(136, 104, "dawn");
  for (int i = 0; i < 4; i++) {
    int y = 130 + i * 24;
    // key to the strip above
    canvas->fillRoundRect(14, y - 10, 8, 10, 2, TWILIGHT[i + 1]);
    canvas->drawRoundRect(14, y - 10, 8, 10, 2, i == 3 ? GRID : TWILIGHT[i + 1]);
    drawText(29, y, name[i], TEXT_DIM);
    drawText(78, y, hourMinute(event[i][0]));
    drawText(132, y, hourMinute(event[i][1]));
  }

  // the Moon
  drawCard(188, 99, 126, 112);
  double ra, dec, lit = moonPosition(now, ra, dec), altitude = altitudeOf(now, ra, dec);
  bool waxing = sin((moonLongitude(daysSinceJ2000(now)) - sunLongitude(daysSinceJ2000(now))) * DEG) > 0;
  drawMoon(251, 131, 26, lit, waxing);
  drawTextCentered(251, 178, String(lit * 100, 0) + "% " + (waxing ? "waxing" : "waning"), WHITE, FONT_BODY);
  String moonEvent = nextMoonEvent(now, altitude > 0);
  drawLabelCentered(251, 191,
                    (altitude > 0 ? "up " + String(altitude, 0) + "\x7f" : String("down")) +
                        (moonEvent.length() ? ", " + moonEvent : String()));
}

// ---- Targets: the list ----
void drawSearchBox() {
  canvas->fillRect(0, 24, 320, 30, BLACK);
  drawCard(2, 27, 312, 24, searchTyping ? ACCENT : CARD_EDGE);
  uint16_t color = searchTyping ? ACCENT : TEXT_DIM;
  // magnifier
  canvas->drawCircle(15, 37, 4, color);
  canvas->drawLine(18, 40, 21, 43, color);
  canvas->drawLine(18, 41, 20, 43, color);
  if (searchTyping || searchText.length()) {
    drawText(28, 44, searchText + (searchTyping ? "_" : ""));
  } else {
    drawText(28, 44, "Search", TEXT_FAINT);
  }
  if (searchText.length()) {
    drawLabelRight(284, 35, String(shownCount) + " found");
    for (int i = 0; i < 2; i++) {
      canvas->drawLine(296 + i, 34, 304 + i, 42, ACCENT);
      canvas->drawLine(304 + i, 34, 296 + i, 42, ACCENT);
    }
  } else if (!searchTyping) {
    drawLabelRight(304, 35, "space", TEXT_FAINT);
  }
}

void drawTargetRow(Target &target, int y, bool picked, time_t now) {
  const int BAR_X = 194;
  drawRow(2, y, 312, 25, picked);
  if (target.favourite) {
    drawStar(13, y + 12, YELLOW);
  } else if (target.planet) {
    canvas->fillCircle(13, y + 12, 4, ORANGE);
  } else if (target.faint) {
    canvas->drawCircle(13, y + 12, 3, ACCENT);
  }
  drawText(25, y + 18, fitText(target.name, BAR_X - 28));
  // the night as a bar: green = well placed, yellow = well placed but the Moon is up
  for (int slot = 0; slot < 48; slot++) {
    bool good = target.goodMask >> slot & 1, moonUp = moonUpMask >> slot & 1;
    uint16_t color = !good ? (picked ? BAR_ON_PICKED : CARD_EDGE) : moonUp ? YELLOW : GREEN;
    canvas->fillRect(BAR_X + slot * 2, y + 8, 2, 9, color);
  }
  // white line = now
  if (now > darkFrom && now < darkUntil) {
    canvas->fillRect(BAR_X + (now - darkFrom) * 96 / (darkUntil - darkFrom), y + 4, 2, 17, WHITE);
  }
  drawLabelRight(310, y + 9, String(target.goodHours, target.goodHours < 9.95 ? 1 : 0),
                 target.goodHours > 0 ? WHITE : TEXT_FAINT);
}

void drawTargets() {
  if (!rankedAt) {
    rankTargets();  // first visit, or the clock was changed
  }
  const char *head = planetOnly              ? "Planets"
                     : favOnly               ? "Favourites"
                     : faintOnly             ? "Faint gems"
                     : rankMode == RANK_NOW  ? "Best now"
                     : rankMode == RANK_DUSK ? "Best at dusk"
                                             : "Best tonight";
  if (showDetail && shownCount) {
    Target &target = targets[shown[selectedRow]];
    drawDetailTop(target);
    if (detailPage == DETAIL_FACTS) {
      drawFactsPage(target);
    } else if (detailPage == DETAIL_PICTURE) {
      drawPicturePage(target);
    } else {
      drawChartPage(target);
    }
    return;
  }
  String aside = !sdReady ? String("no SD card")
                          : String(rankedCount) + (rankedCount == 1 ? " object" : " objects");
  startPage(head, aside);
  if (!rankedCount) {
    drawMessageCard(66, favOnly ? "No favourites yet" : "Nothing to show",
                    favOnly ? "Open a target and tap Fav. Tap the title for the next list."
                            : "Put targets.csv on the SD card. Tap the title for the next list.");
    return;
  }
  time_t now = time(nullptr);
  for (int i = listScroll[SCROLL_TARGETS] / ROW_H;
       i < shownCount && i * ROW_H - listScroll[SCROLL_TARGETS] < listHeight() + 3; i++) {
    drawTargetRow(targets[shown[i]], listTop() + i * ROW_H - (int)listScroll[SCROLL_TARGETS],
                  i == selectedRow, now);
  }
  if (!shownCount) {
    drawMessageCard(66, "No match in this list",
                    "Tap x to clear the search, or the title for the next list.");
  }
  drawScrollBar(listScroll[SCROLL_TARGETS], shownCount);
  // these cover what sticks out above the list
  drawSearchBox();
  drawStatusBar(head, aside);
}

// ---- Targets: files of one target ----
// "M42 Orion" -> /info/M42, "Abell 21 Medusa" -> /info/Abell21
String infoFileBase(const char *name) {
  String rest = name;
  int space = rest.indexOf(' ');
  if (space < 0) return "/info/" + rest;
  String id = rest.substring(0, space);
  if (isdigit(rest[space + 1])) {
    int secondSpace = rest.indexOf(' ', space + 1);
    id += rest.substring(space + 1, secondSpace < 0 ? rest.length() : secondSpace);
  }
  return "/info/" + id;
}

// empty when the card has no picture for it
String picturePath(const Target &target) {
  for (const char *extension : {".jpg", ".bmp"}) {
    String path = infoFileBase(target.name) + extension;
    if (SD.exists(path)) return path;
  }
  return "";
}

// the FIND: line of the info file
String howToFind(const Target &target) {
  File file = SD.open(infoFileBase(target.name) + ".txt");
  while (file && file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    if (line.startsWith("FIND:")) {
      line = line.substring(5);
      line.trim();
      return line;
    }
  }
  return "";
}

// typographic signs to what the small font has
String plainText(String text) {
  const char *REPLACEMENT[][2] = {{"\u00b0", "\x7f"}, {"\u00d7", "x"}, {"\u2013", "-"},   {"\u2014", "-"},
                                  {"\u2212", "-"},    {"\u2010", "-"}, {"\u2011", "-"},   {"\u2018", "'"},
                                  {"\u2019", "'"},    {"\u2032", "'"}, {"\u201c", "\""},  {"\u201d", "\""},
                                  {"\u2033", "\""},   {"\u2248", "~"}, {"\u2026", "..."}, {"\u00a0", " "},
                                  {"\u00b1", "+/-"}};
  for (auto &pair : REPLACEMENT) {
    text.replace(pair[0], pair[1]);
  }
  // drop anything else
  String ascii;
  for (char letter : text) {
    if ((uint8_t)letter < 0x80) ascii += letter;
  }
  return ascii;
}

bool hasDetailPage(const Target &target, int page) {
  if (page == DETAIL_FACTS) return SD.exists(infoFileBase(target.name) + ".txt");
  if (page == DETAIL_PICTURE) return picturePath(target).length() > 0;
  return true;  // the chart needs no file
}

// next page in this direction that has a file, -1 = leave the target
int nextDetailPage(const Target &target, int page, int step) {
  for (page += step; page >= DETAIL_CHART && page <= DETAIL_PICTURE; page += step) {
    if (hasDetailPage(target, page)) return page;
  }
  return -1;
}

// 24-bit BMP, centred in the picture area
bool drawBmpFile(const String &path, int left, int top) {
  File file = SD.open(path);
  uint8_t header[54];
  if (!file || file.read(header, 54) != 54 || header[0] != 'B' || header[1] != 'M') return false;
  uint32_t dataStart;
  int32_t width, height;
  memcpy(&dataStart, header + 10, 4);
  memcpy(&width, header + 18, 4);
  memcpy(&height, header + 22, 4);
  // rows normally run bottom to top
  bool topDown = height < 0;
  height = abs(height);
  if (header[28] != 24 || header[30] || width < 1 || width > PICTURE_W || height < 1 || height > PICTURE_H) {
    return false;
  }
  uint8_t row[(PICTURE_W * 3 + 3) & ~3];
  size_t stride = (width * 3 + 3) & ~3;
  left += (PICTURE_W - width) / 2;
  top += (PICTURE_H - height) / 2;
  for (int line = 0; line < height; line++) {
    if (!file.seek(dataStart + line * stride) || file.read(row, stride) != stride) break;
    for (int x = 0; x < width; x++) {
      canvas->drawPixel(left + x, top + (topDown ? line : height - 1 - line),
                        ((row[x * 3 + 2] & 0xF8) << 8) | ((row[x * 3 + 1] & 0xFC) << 3) | (row[x * 3] >> 3));
    }
  }
  return true;
}

// called by the JPEG decoder for more data; without a buffer it skips the bytes
UINT readJpegBytes(JDEC *decoder, BYTE *buf, UINT count) {
  File &file = ((JpegJob *)decoder->device)->file;
  if (buf) return file.read(buf, count);
  return file.seek(file.position() + count) ? count : 0;
}

// called by the JPEG decoder with a finished block of pixels
UINT drawJpegBlock(JDEC *decoder, void *rgb, JRECT *area) {
  JpegJob *job = (JpegJob *)decoder->device;
  const uint8_t *pixel = (const uint8_t *)rgb;
  for (int y = area->top; y <= area->bottom; y++) {
    for (int x = area->left; x <= area->right; x++, pixel += 3) {
      canvas->drawPixel(job->left + x, job->top + y,
                        ((pixel[0] & 0xF8) << 8) | ((pixel[1] & 0xFC) << 3) | (pixel[2] >> 3));
    }
  }
  return 1;
}

// baseline JPEG, larger ones are halved until they fit
bool drawJpgFile(const String &path, int left, int top) {
  JpegJob job = {SD.open(path), left, top};
  JDEC decoder;
  void *work = malloc(3900);
  bool drawn = work && job.file && jd_prepare(&decoder, readJpegBytes, work, 3900, &job) == JDR_OK;
  if (drawn) {
    int halvings = 0;
    while (halvings < 3 &&
           ((int)(decoder.width >> halvings) > PICTURE_W || (int)(decoder.height >> halvings) > PICTURE_H)) {
      halvings++;
    }
    int width = decoder.width >> halvings, height = decoder.height >> halvings;
    job.left += (PICTURE_W - width) / 2;
    job.top += (PICTURE_H - height) / 2;
    drawn = width <= PICTURE_W && height <= PICTURE_H &&
            jd_decomp(&decoder, drawJpegBlock, halvings) == JDR_OK;
  }
  free(work);
  return drawn;
}

// ---- Targets: pages of one target ----
// name in the top bar, buttons below
void drawDetailTop(Target &target) {
  startPage(fitText(target.name, 180, FONT_BOLD).c_str());
  int nextPage = nextDetailPage(target, detailPage, 1);
  drawButton(0,
             detailPage == DETAIL_CHART   ? "< List"
             : detailPage == DETAIL_FACTS ? "< Chart"
                                          : "< Back",
             WHITE);
  drawButton(1, "", YELLOW, target.favourite);  // filled button = saved
  drawStar(102, 41, target.favourite ? BLACK : YELLOW);
  drawText(115, 46, "Fav", target.favourite ? BLACK : YELLOW);
  drawButton(2, "+ Log", GREEN);
  drawButton(3,
             nextPage == DETAIL_FACTS     ? "Info >"
             : nextPage == DETAIL_PICTURE ? "Photo >"
             : detailPage                 ? "List"
                                          : "No info",
             nextPage >= 0 || detailPage ? ACCENT : GRID);
}

int chartY(double altitude) { return CHART_BOTTOM - constrain(altitude, 0.0, 90.0) * 96 / 90; }

void drawChartPage(Target &target) {
  time_t from, until, now = time(nullptr), peakAt;
  sunBelow(SUNRISE, from, until);
  // no sunset or no sunrise: show 18:00 to 06:00
  if (!until) {
    from = nightTab.noon + DAY / 4;
    until = from + DAY / 2;
  }
  float sinLat = sinf(settings.latitude * DEG), cosLat = cosf(settings.latitude * DEG),
        sinDec = sinf(target.dec * DEG), cosDec = cosf(target.dec * DEG), highest = -90;
  peakAt = from;
  // one column of pixels at a time: sky, area under the curve, Moon, target
  for (int x = 0; x < 288; x++) {
    time_t moment = from + (until - from) * x / 288;
    float sunAltitude = tableAltitude(nightTab.sun, moment),
          moonAltitude = tableAltitude(nightTab.moon, moment),
          altitude =
              asinf(constrain(
                  sinLat * sinDec + cosLat * cosDec * cosf(siderealTime(moment) - target.ra * (float)DEG),
                  -1.0f, 1.0f)) /
              DEG;
    bool good = altitude >= settings.minAltitude && sunAltitude < nightTab.darkLimit;
    canvas->drawFastVLine(24 + x, CHART_BOTTOM - 96, 97,
                          sunAltitude > -6    ? SKY_TWILIGHT
                          : sunAltitude > -18 ? SKY_NAUTICAL
                                              : 0);
    if (good) {
      canvas->drawFastVLine(24 + x, chartY(altitude), CHART_BOTTOM + 1 - chartY(altitude), GOOD_FILL);
    }
    if (moonAltitude > 0 && x % 5 < 2) {
      canvas->fillRect(24 + x, chartY(moonAltitude), 1, 2, YELLOW);
    }
    if (altitude > 0) {
      canvas->fillRect(24 + x, chartY(altitude) - 1, 1, 3, good ? GREEN : ACCENT);
    }
    if (altitude > highest) {
      highest = altitude;
      peakAt = moment;
    }
  }
  // lines at 30 and 60 degrees, and in red the minimum altitude
  for (int line : {30, 60}) {
    for (int x = 24; x < 312; x += 4) {
      canvas->drawPixel(x, chartY(line), GRID);
    }
    drawLabelRight(20, chartY(line) - 4, String(line));
  }
  for (int x = 24; x < 312; x += 8) {
    canvas->drawFastHLine(x, chartY(settings.minAltitude), 4, RED);
  }
  drawHourMarks(from, until, 24, 288, 161, 96);
  canvas->drawRect(23, CHART_BOTTOM - 97, 290, 99, CARD_EDGE);
  drawLabelRight(276, 63, "good", GREEN);
  drawLabelRight(307, 63, "moon", YELLOW);
  // where it is now
  double azimuth, altitude = altitudeOf(now, target.ra, target.dec, &azimuth);
  if (now > from && now < until) {
    int x = 24 + (now - from) * 288 / (until - from);
    canvas->drawFastVLine(x, CHART_BOTTOM - 96, 97, WHITE);
    if (altitude > 0) {
      canvas->fillCircle(x, chartY(altitude), 5, BLACK);
      canvas->fillCircle(x, chartY(altitude), 4, WHITE);
    }
  }
  // four values below the chart
  String name[] = {altitude > 0 ? "Now, " + String(compassPoint(azimuth)) : String("Now"),
                   highest > 0 ? "Peak " + hourMinute(peakAt) : String("Peak"), "Good hours", "Moon away"};
  String value[] = {altitude > 0 ? String(altitude, 0) : String("down"),
                    highest > 0 ? String(highest, 0) : String("down"), String(target.goodHours, 1),
                    String(target.moonDistance, 0)};
  for (int i = 0; i < 4; i++) {
    int x = 2 + i * 80;
    drawCard(x, 172, 76, 40);
    drawLabel(x + 8, 177, name[i]);
    uint16_t color = i == 0 && altitude >= settings.minAltitude ? GREEN
                     : value[i] == "down"                       ? TEXT_DIM
                                                                : WHITE;
    if (i == 2 || value[i] == "down") {
      drawText(x + 8, 206, value[i], color, FONT_HEAD);
    } else {
      drawDegrees(x + 8, 206, value[i], color, FONT_HEAD);
    }
  }
}

// "Label: value" lines as a two-column table
void drawFactsPage(Target &target) {
  const int LINES = 24, VALUE_X = 128, BOTTOM = TAB_Y - 4;
  static String name[LINES], value[LINES];
  int facts = 0, rows = 0;
  bool showFind = !picturePath(target).length();  // FIND normally goes beside the picture
  File file = SD.open(infoFileBase(target.name) + ".txt");
  while (file && file.available() && facts < LINES) {
    String line = file.readStringUntil('\n');
    line.trim();
    line = plainText(line);
    if (!line.length() || (line.startsWith("FIND:") && !showFind)) continue;
    int index = line.indexOf('\t');
    if (index < 0) index = line.indexOf(':');
    name[facts] = index < 0 ? String() : line.substring(0, index);
    value[facts] = line.substring(index + 1);
    name[facts].trim();
    value[facts].trim();
    if (name[facts] == "FIND") name[facts] = "How to find it";
    rows += max(1, wrapText(0, 0, value[facts], name[facts].length() ? 312 - VALUE_X : 306, BLACK,
                            &FONT_LABEL, 1, 99, true));
    facts++;
  }
  // tighter rows for long files
  int lineHeight = constrain((BOTTOM - 60) / max(rows, 1), 10, 13), y = 60;
  // more than 15 lines do not fit: show that something is missing
  if (rows * lineHeight > BOTTOM - 60) drawLabelRight(314, 206, "...", ACCENT);
  for (int index = 0; index < facts && y + lineHeight <= BOTTOM + 1; index++) {
    // a line without a label gets the whole width
    bool wide = !name[index].length();
    int x = wide ? 6 : VALUE_X, width = 312 - x;
    int height = lineHeight * max(1, wrapText(0, 0, value[index], width, BLACK, &FONT_LABEL, 1, 99, true));
    if (index % 2 == 0) canvas->fillRect(2, y, 316, min(height, BOTTOM + 2 - y), CARD_FILL);
    if (!wide) {
      drawLabel(6, y + (lineHeight - 9) / 2, fitText(name[index], VALUE_X - 10, &FONT_LABEL));
    }
    wrapText(x, y + (lineHeight - 9) / 2 + 8, value[index], width, WHITE, &FONT_LABEL, lineHeight, BOTTOM);
    y += height;
  }
}

void drawPicturePage(Target &target) {
  String path = picturePath(target), find = plainText(howToFind(target));
  canvas->drawRect(3, 60, PICTURE_W + 2, PICTURE_H + 2, CARD_EDGE);
  bool drawn = path.endsWith(".jpg") ? drawJpgFile(path, 4, 61) : drawBmpFile(path, 4, 61);
  if (drawn) {
    drawLabelCentered(71, 204, "illustration", TEXT_FAINT);
  } else {
    drawLabelCentered(71, 112, "Cannot read this file.");
    drawLabelCentered(71, 126, "Use a baseline .jpg or a");
    drawLabelCentered(71, 138, "24-bit .bmp, 134 x 140.");
  }
  double azimuth, altitude = altitudeOf(time(nullptr), target.ra, target.dec, &azimuth);
  drawCard(144, 60, 172, 48);
  drawLabel(154, 66, "Right now");
  if (altitude > 0) {
    drawDegrees(154, 99, String(altitude, 0), altitude >= settings.minAltitude ? GREEN : WHITE, FONT_HEAD);
    drawText(canvas->getCursorX() + 14, 99, compassPoint(azimuth), WHITE, FONT_HEAD);
  } else {
    drawText(154, 97, "below horizon", TEXT_DIM);
  }
  if (!find.length()) return;
  drawCard(144, 114, 172, 88);
  drawLabel(154, 120, "How to find it");
  find.replace("\x7f", " deg");  // the body font has no degree sign
  bool roomy = wrapText(0, 0, find, 152, BLACK, FONT_BODY, 1, 99, true) <= 3;
  wrapText(154, roomy ? 148 : 143, find, 152, WHITE, roomy ? FONT_BODY : &FONT_LABEL, roomy ? 20 : 12, 198);
}

// ---- Sky ----
void drawSky() {
  long age = time(nullptr) - forecast.loadedAt;
  startPage("Sky now", !weatherKnown             ? String()
                       : forecastDistanceKm > 30 ? "for " + String(forecastDistanceKm) + " km away"
                       : age < 1.5 * HOUR        ? "updated " + hourMinute(forecast.loadedAt)
                                                 : "loaded " + durationText(age) + " ago");
  if (!weatherKnown) {
    drawMessageCard(66, "No forecast", noForecastReason());
    return;
  }
  int cloudPercent = weatherNow[CLOUD] + 0.5;
  drawText(8, 55, String(cloudPercent) + "%", WHITE, FONT_BIG);
  int wordX = canvas->getCursorX() + 12;
  drawText(wordX, 45,
           cloudPercent < 20   ? "Clear sky"
           : cloudPercent < 60 ? "Partly cloudy"
                               : "Cloudy",
           cloudColour(cloudPercent), FONT_HEAD);
  drawLabel(wordX, 51, "cloud cover");
  String value[] = {String(weatherNow[TEMPERATURE], 1), String(weatherNow[HUMIDITY], 0),
                    String(weatherNow[WIND], 1), String(dewGapNow(), 1)};
  const char *name[] = {"Temp C", "Humidity %", "Wind km/h", "Dew gap C"};
  for (int i = 0; i < 4; i++) {
    int x = 2 + i * 80;
    bool warn = i == 3 && dewLikely();
    drawCard(x, 64, 76, 42, warn ? RED : CARD_EDGE);
    drawLabel(x + 8, 69, name[i]);
    drawText(x + 8, 99, value[i], warn ? RED : WHITE, FONT_HEAD);
  }
  drawCard(2, 110, 316, 102);
  drawLabel(10, 115,
            forecastEnd() - time(nullptr) > 23 * HOUR ? String("Cloud, next 24 hours")
                                                      : "Cloud, forecast ends " + weekdayTime(forecastEnd()));
  canvas->fillRoundRect(272, 115, 10, 9, 2, DARK_HOURS);
  canvas->drawRoundRect(272, 115, 10, 9, 2, SKY_TWILIGHT);
  drawLabelRight(308, 115, "dark");
  // one bar per hour
  updateNightTable();
  time_t now = time(nullptr);
  double ra, dec;
  int start = (now - forecast.firstHour) / HOUR;
  for (int i = 0; i < 24 && start + i < forecast.hours; i++) {
    int cloud = forecast.cloud[start + i], x = 16 + i * 12, height = 2 + cloud * 62 / 100;
    time_t hour = forecast.firstHour + (start + i) * HOUR;
    sunPosition(hour, ra, dec);
    // dark hours
    if (altitudeOf(hour, ra, dec) < nightTab.darkLimit) {
      canvas->fillRect(x - 1, 130, 12, 67, DARK_HOURS);
    }
    // 50 % line
    for (int dot = 0; dot < 12; dot += 4) {
      canvas->drawPixel(x - 1 + dot, 165, GRID);
    }
    canvas->fillRect(x, 197 - height, 10, height, cloudColour(cloud));
    int localHour = (hour + utcOffsetSeconds()) / HOUR % 24;
    if (localHour % 3 == 0) drawLabelCentered(x + 5, 200, String(localHour));
  }
}

// ---- Mesh ----
void drawMesh() {
  startPage("Mesh",
            loraReady ? String(settings.loraMhz, 1) + " MHz, " + String(loraPower()) + " dBm" : String());
  if (!loraReady) {
    drawMessageCard(66, settings.loraMhz > 0 ? "Radio does not answer" : "Radio is off",
                    settings.loraMhz > 0 ? "Restart the T-Deck and check the frequency in Setup."
                                         : "Pick your LoRa region in Setup to hear other observers.");
    return;
  }
  unreadMessage = false;
  const char *BUTTON[] = {"Share sky", "Quick", "Type"};
  for (int i = 0; i < 3; i++) {
    int x = 2 + i * 107;
    drawCard(x, 27, 102, 31, settings.loraTransmit ? ACCENT : CARD_EDGE);
    drawTextCentered(x + 51, 47, BUTTON[i], settings.loraTransmit ? WHITE : TEXT_FAINT, FONT_BODY);
  }
  drawHeading(64, "OBSERVERS");
  time_t now = time(nullptr);
  int y = 77;
  for (auto &peer : peers) {
    if (peer.time) {
      drawLabel(6, y, peer.name, WHITE);
      if (peer.hasSky) {
        drawLabel(72, y, "cloud " + String(peer.cloud) + "%", cloudColour(peer.cloud));
        drawLabel(130, y,
                  "score " + (peer.score < 0 ? String("-") : String(peer.score)) + ",  " +
                      String(peer.temperature, 1) + "\x7f" + (peer.dew ? ",  dew" : ""));
      }
      drawLabelRight(314, y,
                     (peer.time < CLOCK_VALID && clockOK() ? String("earlier")
                      : now - peer.time < 60               ? String("now")
                                                           : durationText(now - peer.time) + " ago") +
                         ", " + String(peer.rssi) + " dBm",
                     TEXT_FAINT);
      if (peer.hasSensor) {
        if (peer.hasSky) y += 11;
        drawLabel(72, y, "Seestar sensor " + String(peer.sensorTemperature, 1) + "\x7f", ACCENT);
      }
      y += 13;
    }
  }
  if (y == 77) {
    drawLabel(6, y, "Nobody heard yet", TEXT_FAINT);
    y += 13;
  }
  y += 3;
  drawHeading(y, "MESSAGES");
  y += 13;
  if (!inbox[0].time) drawLabel(6, y, "Nothing received yet", TEXT_FAINT);
  for (auto &message : inbox) {
    if (!message.time || y > (message.sentAt ? 178 : 187)) break;
    drawLabel(6, y, stampText(message.time), TEXT_FAINT);
    drawLabel(36, y, message.sender, message.sentAt ? ACCENT : YELLOW);
    int x = canvas->getCursorX() + 6;
    // long text gets a line of its own
    if (textWidth(message.text, &FONT_LABEL) > 314 - x) {
      y += 11;
      x = 36;
    }
    drawLabel(x, y, fitText(message.text, 314 - x, &FONT_LABEL), WHITE);
    // my own message: who has it?
    if (message.sentAt) {
      y += 11;
      bool waiting = !message.receivedBy.length() && millis() - message.sentAt < ANSWER_WAIT_MS;
      drawLabel(36, y,
                message.receivedBy.length() ? fitText("Received by " + message.receivedBy, 278, &FONT_LABEL)
                : waiting                   ? String("Waiting for an answer...")
                                            : String("No answer"),
                message.receivedBy.length() ? GREEN
                : waiting                   ? TEXT_FAINT
                                            : YELLOW);
    } else if (canvas->getCursorX() < 280) {
      drawLabelRight(314, y, String(message.rssi) + " dBm", TEXT_FAINT);
    }
    y += 13;
  }
  // note at the bottom
  canvas->fillRect(0, 201, 320, 13, BLACK);
  if (meshNote.length()) {
    drawLabel(6, 203, fitText(meshNote, 308, &FONT_LABEL), ACCENT);
  } else if (!settings.loraRegion) {
    drawLabel(6, 203, "Pick your LoRa region in Setup for full range", YELLOW);
  } else {
    drawLabel(6, 203,
              settings.loraTransmit ? "r: share sky    q: quick message    m: type"
                                    : "Listening only. Switch LoRa transmit on in Setup to talk.",
              TEXT_FAINT);
  }
}

// ---- Scope ----
void drawScope() {
  startPage("Scope", !seestar.connected              ? String()
                     : settings.mode == MODE_SEESTAR ? seestarName()
                                                     : seestarHost.substring(0, seestarHost.indexOf(':')));
  const char *FILTER_NAME[] = {"Dark", "IR", "LP"};
  canvas->fillCircle(12, 37, 4, seestar.connected ? GREEN : GRID);
  drawText(24, 43, fitText(seestar.connected ? "Seestar connected" : seestar.status, 288),
           seestar.connected ? WHITE : TEXT_DIM);
  // the readings come from the Seestar's Alpaca server, which is off by default
  if (seestar.helpHeading.length()) {
    drawCard(2, 52, 316, 120);
    drawText(14, 73, seestar.helpHeading, WHITE, FONT_BOLD);
    const char *STEP[] = {
        "In the Seestar app on your phone:", "Me > Device Management > Assistive Features > Alpaca",
        "Already on? Switch it off and on, then wait 2 minutes.",
        "Do this before you stack: it stops the tracking."};
    for (int i = 0; i < 4; i++) {
      drawLabel(14, 84 + i * 17, STEP[i], i == 1 ? ACCENT : i == 3 ? YELLOW : TEXT_DIM);
    }
    drawLabel(14, 155, "This page keeps trying by itself.", TEXT_FAINT);
    drawLabel(8, 180,
              weatherKnown ? String(dewLikely() ? "Heater advised" : "No heater needed") + ", " +
                                 String(dewGapNow(), 1) + "\x7f above the dew point"
                           : String("No weather for now, so no heater advice"));
    return;
  }
  if (seestar.connected) {
    drawCard(2, 52, 156, 58);
    drawLabel(14, 60, "Sensor temperature");
    drawDegrees(14, 100, String(seestar.sensorTemperature, 1), WHITE, FONT_BIG);
  } else {
    drawValueCard(2, 52, "Sensor temperature", "--", TEXT_FAINT);
  }
  if (weatherKnown) {
    drawValueCard(162, 52, "Heater advised", dewLikely() ? "YES" : "NO", dewLikely() ? RED : GREEN);
  } else {
    drawValueCard(162, 52, "Heater advised", "--", TEXT_FAINT);
  }
  bool filterKnown = seestar.filter >= 0 && seestar.filter < 3;
  drawValueCard(2, 114, "Filter", filterKnown ? FILTER_NAME[seestar.filter] : "--",
                filterKnown ? ACCENT : TEXT_FAINT);
  drawValueCard(162, 114, "Focus position",
                seestar.focusPosition < 0 ? String("--") : String(seestar.focusPosition),
                seestar.focusPosition < 0 ? TEXT_FAINT : WHITE);
  drawLabel(8, 180,
            weatherKnown ? "Outside " + String(weatherNow[TEMPERATURE], 1) + "\x7f C, " +
                               String(dewGapNow(), 1) + "\x7f above the dew point"
                         : String(forecast.hours && !clockOK() ? "Set the clock (t) to use the saved forecast"
                                                               : "No weather for now, so no heater advice"));
  drawLabel(8, 194,
            settings.mode == MODE_SEESTAR && !wifiLinked()
                ? "Setup > Mode help shows what the T-Deck needs to find it"
                : "Check the heater itself in the Seestar app",
            TEXT_FAINT);
}

// ---- Setup ----
// what the Setup screen shows on the right; empty = this row opens something
String settingValue(int id) {
  switch (id) {
    case SET_LATITUDE: return !placeKnown() ? String("not set") : String(settings.latitude, 4);
    case SET_LONGITUDE: return String(settings.longitude, 4);
    case SET_UTC_OFFSET: return String(settings.utcOffset, 1) + " h";
    case SET_MIN_ALTITUDE: return String(settings.minAltitude, 0) + " deg";
    case SET_DIM_AFTER: return settings.dimMinutes ? String(settings.dimMinutes) + " min" : String("never");
    case SET_OFF_AFTER: return settings.offMinutes ? String(settings.offMinutes) + " min" : String("never");
    case SET_HOME_WIFI: return settings.homeSsid.length() ? settings.homeSsid : String("not set");
    case SET_HOME_PASSWORD: return settings.homePassword.length() ? "****" : "none";
    case SET_CALLSIGN: return settings.callsign;
    case SET_GPS_BAUD: return String(settings.gpsBaud);
    case SET_LORA_MHZ:
      return settings.loraMhz <= 0 ? String("off")
             : loraReady           ? String(settings.loraMhz, 3)
                                   : String("radio failed");
    case SET_SEESTAR_WIFI: return settings.seestarSsid.length() ? settings.seestarSsid : String("automatic");
    case SET_SEESTAR_PASSWORD: return settings.seestarPassword.length() ? "****" : "none";
    case SET_MODE: return MODE_NAME[settings.mode];
    case SET_LORA_REGION:
      return settings.loraRegion    ? REGION[settings.loraRegion].name
             : settings.loraMhz > 0 ? "not chosen"
                                    : "off";
    case SET_MODE_HELP: {
      int missing = countMissingNeeds(settings.mode);
      return missing ? String(missing) + " missing" : String("all set");
    }
    case SET_SEESTAR_IP:
      return settings.seestarAddress.length() ? settings.seestarAddress : String("automatic");
  }
  return "";
}

void drawSettings() {
  String batteryText = "battery " + String(batteryPercent()) + "%, " + String(batteryMv / 1000.0, 2) + " V";
  startPage("Setup");
  for (int i = listScroll[SCROLL_SETUP] / ROW_H;
       i < SETUP_ROWS && i * ROW_H - listScroll[SCROLL_SETUP] < listHeight(); i++) {
    int y = listTop() + i * ROW_H - (int)listScroll[SCROLL_SETUP], id = SETUP_ROW[i];
    if (id >= FIRST_GROUP) {
      drawHeading(y + 13, GROUP_NAME[id - FIRST_GROUP]);
      continue;
    }
    drawRow(2, y, 312, 25, i == setupSelected);
    drawText(12, y + 18, SETTING_NAME[id]);
    if (id == SET_NIGHT_MODE || id == SET_LORA_TRANSMIT || id == SET_SOUND || id == SET_KEYBOARD_LIGHT ||
        id == SET_ALARM) {
      bool switchedOn = id == SET_NIGHT_MODE       ? nightMode
                        : id == SET_LORA_TRANSMIT  ? settings.loraTransmit
                        : id == SET_KEYBOARD_LIGHT ? settings.keyboardLightOn
                        : id == SET_ALARM          ? settings.alarmOn
                                                   : settings.soundOn;
      // drawn as an on/off switch
      canvas->fillRoundRect(276, y + 6, 28, 14, 7, switchedOn ? ACCENT : CARD_EDGE);
      canvas->fillCircle(switchedOn ? 297 : 283, y + 12, 5, switchedOn ? WHITE : TEXT_DIM);
    } else if (id == SET_BRIGHTNESS || id == SET_NIGHT_BRIGHTNESS) {
      drawMeter(224, y + 10, 80,
                (id == SET_BRIGHTNESS ? settings.brightness : settings.nightBrightness) * 100 / 16, ACCENT);
    } else {
      String value = settingValue(id);
      int valueWidth = 292 - 12 - textWidth(SETTING_NAME[id], FONT_BODY) - 12;
      if (value.length()) {
        drawTextRight(304, y + 18, fitText(value, valueWidth), ACCENT, FONT_BODY);
      } else {
        // an arrow: this opens something
        for (int stroke = 0; stroke < 2; stroke++) {
          canvas->drawLine(298 + stroke, y + 8, 302 + stroke, y + 12, TEXT_DIM);
          canvas->drawLine(302 + stroke, y + 12, 298 + stroke, y + 16, TEXT_DIM);
        }
      }
    }
  }
  drawScrollBar(listScroll[SCROLL_SETUP], SETUP_ROWS);
  drawStatusBar("Setup", batteryText);
}

// =====================================================================================================
// 7  INPUT: KEYBOARD, TOUCH, TRACKBALL
// =====================================================================================================

char readKey() {
  Wire.requestFrom(KEYBOARD_ADDRESS, 1);
  return Wire.available() ? Wire.read() : 0;
}

bool readTouchRegisters(uint16_t address, uint8_t *buffer, int count) {
  Wire.beginTransmission(touchAddress);
  Wire.write(address >> 8);
  Wire.write(address & 0xFF);
  if (Wire.endTransmission(false) || Wire.requestFrom((int)touchAddress, count) != count) return false;
  for (int i = 0; i < count; i++) {
    buffer[i] = Wire.read();
  }
  return true;
}

// reports a gesture once the finger is lifted; x and y are where it started
int readGesture(int &x, int &y) {
  static uint32_t seenAt = 0;
  uint8_t status, point[4];
  if (!touchAddress) return GESTURE_NONE;
  bool lifted = fingerDown && millis() - seenAt > 150;
  if (readTouchRegisters(0x814E, &status, 1) && (status & 0x80)) {
    if ((status & 0x0F) && readTouchRegisters(0x8150, point, 4)) {
      // the panel is mounted in portrait: swap and flip
      touchNowX = point[2] | point[3] << 8;
      touchNowY = 239 - (point[0] | point[1] << 8);
      if (!fingerDown) {
        fingerDown = true;
        touchStartX = touchNowX;
        touchStartY = touchNowY;
      }
      seenAt = millis();
      lifted = false;
    } else {
      lifted = fingerDown;
    }
    // tell the chip that this reading was taken
    Wire.beginTransmission(touchAddress);
    Wire.write(0x81);
    Wire.write(0x4E);
    Wire.write((uint8_t)0);
    Wire.endTransmission();
  }
  if (!lifted) return GESTURE_NONE;
  fingerDown = false;
  x = touchStartX;
  y = touchStartY;
  int dx = touchNowX - touchStartX, dy = touchNowY - touchStartY;
  if (abs(dx) > 50 && abs(dx) > abs(dy)) return dx < 0 ? GESTURE_LEFT : GESTURE_RIGHT;
  if (abs(dy) > 40) return dy < 0 ? GESTURE_UP : GESTURE_DOWN;
  return GESTURE_TAP;
}

// trackball: w up, s down, a left, d right
char readTrackball() {
  static const uint8_t PIN[] = {PIN_BALL_UP, PIN_BALL_DOWN, PIN_BALL_LEFT, PIN_BALL_RIGHT};
  static int lastLevel[4];
  static bool primed = false;
  static uint32_t movedAt = 0;
  char direction = 0;
  for (int i = 0; i < 4; i++) {
    int level = digitalRead(PIN[i]);
    if (primed && level == lastLevel[i]) continue;
    // the pins may rest high or low: the first look is no movement
    lastLevel[i] = level;
    if (!primed) continue;
    if (i < 2) {
      direction = "ws"[i];
      movedAt = millis();
    } else if (millis() - movedAt > 300) {
      // sideways: once per flick, and not while rolling up or down
      direction = "ad"[i - 2];
      movedAt = millis();
    }
  }
  primed = true;
  return direction;
}

// questions let the screen time out too; true = this input only woke it up
bool wokeByInput(bool used) {
  bool wasOff = !screenPower;
  if (used) lastInputAt = millis();
  if (used && wasOff) {
    screenPower = POWER_ON;
    updateLights();
  }
  if (!used && screenPower && settings.offMinutes && millis() - lastInputAt > settings.offMinutes * 60000UL) {
    screenPower = POWER_OFF;
    updateLights();
  }
  return used && wasOff;
}

// used in the loops of questions and lists. clickDown remembers the trackball button between two calls
Input readInput(bool &clickDown) {
  delay(20);
  pollRadio();  // messages that arrive meanwhile are kept
  Input input = {};
  input.gesture = readGesture(input.x, input.y);
  input.typed = readKey();
  input.roll = readTrackball();
  bool down = !digitalRead(PIN_BALL_CLICK);
  input.clicked = clickDown && !down;
  input.used = input.gesture || input.typed || input.roll || down || clickDown;
  clickDown = down;
  return input;
}

// after a press that only woke the screen
void waitForRelease(bool &clickDown) {
  while (!digitalRead(PIN_BALL_CLICK)) {
    delay(10);
  }
  clickDown = false;
}

// ---- scrolling ----
// the list follows the finger, then coasts; true when it moved
bool scrollWithFinger(float &position, int bottom) {
  static int lastY;
  static bool wasDown = false;
  float before = position;
  // this touch only stops a coasting list
  if (fingerDown && !wasDown) scrollCaught = fabs(scrollSpeed) > 1;
  wasDown = fingerDown;
  if (fingerDown) {
    int dy = touchNowY - touchStartY;
    if (!dragging && abs(dy) > 8 && abs(dy) > abs(touchNowX - touchStartX)) {
      dragging = true;
      lastY = touchStartY;
    }
    if (dragging) {
      scrollSpeed = 0.4 * scrollSpeed + 0.6 * (lastY - touchNowY);
      position += lastY - touchNowY;
      lastY = touchNowY;
      lastInputAt = millis();
    } else {
      scrollSpeed = 0;
    }
  } else if (fabs(scrollSpeed) > 1) {
    position += scrollSpeed;
    scrollSpeed *= 0.88;
  }
  position = constrain(position, 0, bottom);
  return position != before;
}

// scrolls the Targets or Setup list when one is open
void scrollOpenList() {
  bool isList = screen == SCREEN_SETUP || (screen == SCREEN_TARGETS && !showDetail);
  if (!isList || !screenPower) {
    dragging = scrollCaught = false;
    scrollSpeed = 0;
    return;
  }
  int rows = screen == SCREEN_SETUP ? SETUP_ROWS : shownCount;
  float &position = listScroll[screen == SCREEN_SETUP ? SCROLL_SETUP : SCROLL_TARGETS];
  if (scrollWithFinger(position, max(0, rows * ROW_H - listHeight()))) draw();
}

// keep the key-selected row on screen
void keepRowVisible(float &position, int row) {
  if (row * ROW_H < position) position = row * ROW_H;
  if (row * ROW_H + ROW_H > position + listHeight()) {
    position = row * ROW_H + ROW_H - listHeight();
  }
}

// next row that is not a heading
void moveSetupSelection(int direction) {
  int row = setupSelected + direction;
  while (row > 0 && row < SETUP_ROWS && SETUP_ROW[row] >= FIRST_GROUP) {
    row += direction;
  }
  if (row > 0 && row < SETUP_ROWS) setupSelected = row;
  // show the heading above it as well
  if (SETUP_ROW[setupSelected - 1] >= FIRST_GROUP) {
    keepRowVisible(listScroll[SCROLL_SETUP], setupSelected - 1);
  }
  keepRowVisible(listScroll[SCROLL_SETUP], setupSelected);
}

// ---- touch and typing on the main screens ----
// turns a gesture into the key that does the same, 0 = nothing
char readTouchAsKey() {
  int x, y, gesture = readGesture(x, y);
  if (!gesture) return 0;
  if (dragging) {
    dragging = scrollCaught = false;
    return 0;
  }
  bool asleep = !screenPower;
  lastInputAt = millis();
  // wakes the screen or confirms an alarm, wherever the tap was
  if (asleep || alarmText.length()) return 'p';
  if (scrollCaught) {
    scrollCaught = false;
    if (y >= listTop() && y < TAB_Y - 2) return 0;
  }
  if (gesture == GESTURE_LEFT) return 'd';
  if (gesture == GESTURE_RIGHT) return 'a';
  bool isList = screen == SCREEN_TARGETS && !showDetail;
  if (gesture == GESTURE_UP || gesture == GESTURE_DOWN) {
    return 0;  // these scroll instead
  }
  // the tabs
  if (y >= TAB_Y - 2) return TAB_ORDER[constrain(x / 53, 0, 5)];
  if (screen == SCREEN_SETUP) {
    int row = (y - listTop() + (int)listScroll[SCROLL_SETUP]) / ROW_H;
    if (y < listTop() || row >= SETUP_ROWS || SETUP_ROW[row] >= FIRST_GROUP) return 0;
    setupSelected = row;
    return KEY_ENTER;
  }
  // the pages "Welcome" and "No clock"
  if (!placeKnown() && screen < SCREEN_MESH) return '5';
  if (!clockOK() && screen < SCREEN_MESH) return 't';
  if (screen == SCREEN_TONIGHT && (showScoreCard || (x > 228 && y >= 26 && y < 56))) return 'i';
  if (screen == SCREEN_MESH && y >= 27) return y < 60 ? (x < 107 ? 'r' : x < 214 ? 'q' : 'm') : 0;
  // status bar: clock = night mode, title = next list
  if (y < 27) return x > 250 ? 'n' : isList ? 'f' : 0;
  // search box, and the x that clears it
  if (isList && y < 54) return x > 280 && searchText.length() ? KEY_BACKSPACE : ' ';
  if (isList) {
    int row = (y - 54 + (int)listScroll[SCROLL_TARGETS]) / ROW_H;
    if (row >= shownCount) return 0;
    selectedRow = row;
    return KEY_ENTER;
  }
  // big buttons
  if (screen == SCREEN_TARGETS && y < 59) {
    const char BUTTON_KEY[] = {KEY_BACKSPACE, 'b', 'l', '>'};
    return BUTTON_KEY[constrain(x / 80, 0, 3)];
  }
  if (screen == SCREEN_TARGETS) return KEY_ENTER;
  return screen == SCREEN_SKY || screen == SCREEN_SCOPE ? 'r' : 0;
}

// keyboard input while the search box is active
void typeInSearch(char typed) {
  lastInputAt = millis();
  if (typed == KEY_ENTER) {
    searchTyping = false;
  } else if (typed == KEY_BACKSPACE) {
    if (searchText.length()) {
      searchText.remove(searchText.length() - 1);
      applySearch();
    } else {
      searchTyping = false;
    }
  } else if (typed >= 32 && typed < 127 && searchText.length() < 19) {
    searchText += typed;
    applySearch();
  } else {
    return;
  }
  draw();
}

// =====================================================================================================
// 8  QUESTIONS AND LISTS ON THE SCREEN
// =====================================================================================================

const int HELP_PICKED = 10;                                    // see askChoice()
const int LIST_BACK = -1, LIST_EXTRA1 = -2, LIST_EXTRA2 = -3;  // see askFromList()

// about 28 x 26
void drawModeIcon(int mode, int cx, int cy, uint16_t color) {
  // Wi-Fi waves
  if (mode == MODE_FULL) {
    for (int y = -20; y <= 0; y++) {
      for (int x = -16; x <= 16; x++) {
        float distance = sqrtf(x * x + y * y);
        if (abs(x) <= -y + 1 &&
            (distance < 4 || (distance > 7.5 && distance < 11) || (distance > 14.5 && distance < 18))) {
          canvas->drawPixel(cx + x, cy + 9 + y, color);
        }
      }
    }
  } else if (mode == MODE_SEESTAR) {
    // telescope on a tripod
    for (int i = 0; i < 7; i++) {
      canvas->drawLine(cx - 12 + i / 2, cy - 1 + i, cx + 8 + i / 2, cy - 11 + i, color);
      canvas->drawLine(cx - 11 + i / 2, cy - 1 + i, cx + 9 + i / 2, cy - 11 + i, color);
    }
    for (int i = 0; i < 2; i++) {
      canvas->drawLine(cx + i, cy + 1, cx - 7 + i, cy + 13, color);
      canvas->drawLine(cx + i, cy + 1, cx + 7 + i, cy + 13, color);
      canvas->drawLine(cx + i, cy + 1, cx + i, cy + 13, color);
    }
  } else {
    // tent under the moon
    canvas->fillTriangle(cx - 2, cy - 8, cx - 15, cy + 12, cx + 11, cy + 12, color);
    canvas->fillTriangle(cx - 2, cy + 1, cx - 7, cy + 12, cx + 3, cy + 12, ROW_PICKED);
    canvas->fillCircle(cx + 11, cy - 8, 5, color);
    canvas->fillCircle(cx + 13, cy - 10, 4, ROW_PICKED);
  }
}

// A question with three big cards. Returns 0 to 2, plus HELP_PICKED when the ? of a card was picked. With a
// countdown in seconds it picks "initial" when nobody answers; 0 = wait for ever
int askChoice(const char *head, const Choice *card, int initial, int countdown, bool withIcons) {
  int pick = initial, shownSeconds = -1;
  bool redraw = true, clickDown = false;
  uint32_t openedAt = millis();
  lastInputAt = openedAt;
  for (;;) {
    // the countdown, until somebody touches anything
    int secondsLeft = countdown - (int)((millis() - openedAt) / 1000);
    if (countdown && secondsLeft <= 0) {
      return pick;  // nobody there: carry on as last time
    }
    if (countdown && secondsLeft != shownSeconds) {
      shownSeconds = secondsLeft;
      redraw = true;
    }
    if (redraw) {
      startPage(head);
      for (int i = 0; i < 3; i++) {
        int y = 30 + i * 62, x = withIcons ? 62 : 20;
        bool picked = i == pick;
        canvas->fillRoundRect(6, y, 308, 57, 9, picked ? ROW_PICKED : CARD_FILL);
        canvas->drawRoundRect(6, y, 308, 57, 9, picked ? ACCENT : CARD_EDGE);
        if (withIcons) {
          canvas->fillCircle(34, y + 28, 22, ROW_PICKED);
          drawModeIcon(i, 34, y + 28, picked ? WHITE : TEXT_DIM);
        }
        drawText(x, y + 23, card[i].name, WHITE, FONT_HEAD);
        drawLabel(x, y + 30, card[i].line1, picked ? WHITE : TEXT_DIM);
        drawLabel(x, y + 43, fitText(card[i].line2, (withIcons ? 270 : 306) - x, &FONT_LABEL),
                  picked ? ACCENT : TEXT_FAINT);
        if (withIcons) {
          canvas->drawCircle(291, y + 28, 13, picked ? WHITE : ACCENT);
          drawTextCentered(290, y + 34, "?", picked ? WHITE : ACCENT, FONT_BOLD);
        }
      }
      drawLabelCentered(
          160, 223,
          (countdown ? String(card[pick].name) + " starts in " + String(secondsLeft) + " s. " : String()) +
              (withIcons ? "Tap a mode, or ? to see what it needs." : "Tap one, or use the trackball."),
          TEXT_DIM);
      showCanvas();
      redraw = false;
    }
    Input input = readInput(clickDown);
    // leftovers from before the question
    if (millis() - openedAt < 300) {
      clickDown = false;
      continue;
    }
    // someone is there: wait for the answer
    if (input.used) {
      countdown = 0;
      redraw = true;
    }
    // that press only woke the screen
    if (wokeByInput(input.used)) {
      waitForRelease(clickDown);
      continue;
    }
    if (input.roll == 'w' || input.roll == 's') {
      pick = constrain(pick + (input.roll == 'w' ? -1 : 1), 0, 2);
    }
    if (input.clicked || input.typed == KEY_ENTER) return pick;
    if (withIcons && (input.typed == '?' || input.typed == 'h' || input.roll == 'd')) {
      return HELP_PICKED + pick;
    }
    if (input.gesture == GESTURE_TAP && input.y >= 28 && input.y < 214) {
      return (input.y - 28) / 62 + (withIcons && input.x >= 264 ? HELP_PICKED : 0);
    }
    for (int i = 0; i < 3 && input.typed; i++) {
      if (input.typed == '1' + i || tolower(input.typed) == tolower(card[i].name[0])) return i;
    }
  }
}

// a question that is answered on the keyboard; a tap cancels it, see askCancelled
String askText(const char *head, const String &hint, String answer = "") {
  bool redraw = true;
  askCancelled = false;
  lastInputAt = millis();
  for (;;) {
    if (redraw) {
      startPage(head);
      wrapText(12, 50, hint, 296, TEXT_DIM, FONT_BODY, 20, 75);
      drawCard(8, 86, 304, 34, ACCENT);
      // long input: keep the end in view
      String tail = answer + "_";
      while (textWidth(tail, FONT_BODY) > 284) {
        tail.remove(0, 1);
      }
      drawText(18, 108, tail);
      drawLabel(12, 132, "Enter: OK");
      drawLabel(80, 132, "Tap the screen: cancel");
      drawLabelRight(308, 132, String(answer.length()) + " / 63", TEXT_FAINT);
      showCanvas();
      redraw = false;
    }
    delay(20);
    pollRadio();  // messages that arrive meanwhile are kept
    int x, y;
    bool tapped = readGesture(x, y) == GESTURE_TAP;
    char typed = readKey();
    if (wokeByInput(tapped || typed)) continue;
    if (tapped) {
      askCancelled = true;
      return "";
    }
    if (typed == KEY_ENTER) return answer;
    if (typed == KEY_BACKSPACE && answer.length()) {
      answer.remove(answer.length() - 1);
      redraw = true;
    } else if (typed >= 32 && typed < 127 && answer.length() < 63) {
      answer += typed;
      redraw = true;
    }
  }
}

// Shows the rows in pickRow[]. Returns the picked row, or LIST_BACK, LIST_EXTRA1 or LIST_EXTRA2 for the
// buttons below the list; an extra button without a name is left out. refresh(), when given, may change the
// rows meanwhile and returns true when it did
int askFromList(const char *head, int start, const char *extra1, const char *extra2, bool (*refresh)()) {
  const int PITCH = 31, TOP = 27, ROOM = 186;
  const char *FOOTER[] = {"< Back", extra1, extra2};
  int footerButtons = extra2 ? 3 : extra1 ? 2 : 1;
  int pick = start;
  float position = 0, glideTo = -1;
  bool redraw = true, clickDown = false;
  lastInputAt = millis();
  dragging = scrollCaught = false;
  scrollSpeed = 0;
  // moves the list, if necessary, until the picked row is in view
  auto showPicked = [&]() {
    if (pick >= pickCount) return;
    float target = glideTo >= 0 ? glideTo : position;
    if (pick * PITCH < target) target = pick * PITCH;
    if ((pick + 1) * PITCH > target + ROOM) target = (pick + 1) * PITCH - ROOM;
    if (target != position) glideTo = target;
  };
  // open with the current choice in view
  showPicked();
  if (glideTo >= 0) {
    position = glideTo;
    glideTo = -1;
  }
  for (;;) {
    // new rows: start at the top
    if (refresh && refresh()) {
      redraw = true;
      pick = 0;
      position = 0;
      glideTo = -1;
      scrollSpeed = 0;
    }
    int lastPick = pickCount + footerButtons - 1, bottom = max(0, pickCount * PITCH - ROOM);
    pick = constrain(pick, 0, lastPick);
    if (screenPower && scrollWithFinger(position, bottom)) {
      redraw = true;
      glideTo = -1;
    }
    // the trackball glides too
    if (glideTo >= 0) {
      position = fabs(glideTo - position) < 1.5 ? glideTo : position + (glideTo - position) * 0.4f;
      if (position == glideTo) glideTo = -1;
      redraw = true;
    }
    if (redraw) {
      canvas->fillScreen(BLACK);
      for (int index = position / PITCH; index < pickCount && index * PITCH - position < ROOM; index++) {
        int y = TOP + index * PITCH - (int)position, x = 14;
        bool isPicked = index == pick;
        ListRow &row = pickRow[index];
        drawRow(4, y, 306, PITCH - 2, isPicked);
        if (row.signal >= 0) {
          drawSignalBars(x, y + 8, row.signal, GREEN);
          x += 24;
        }
        if (row.current) {
          drawNeedMark(NEED_READY, x + 6, y + 14);
          x += 20;
        }
        int valueWidth = row.value.length() ? textWidth(row.value, &FONT_LABEL) + 12 : 0;
        drawText(x, y + 20, fitText(plainText(row.name), 298 - x - valueWidth), WHITE);
        drawLabelRight(302, y + 11, row.value, isPicked ? WHITE : TEXT_DIM);
      }
      if (!pickCount) drawMessageCard(66, pickEmptyText);
      if (bottom) {
        int barHeight = max(16, ROOM * ROOM / (pickCount * PITCH));
        canvas->fillRoundRect(314, TOP + position * (ROOM - barHeight) / bottom, 3, barHeight, 1, ACCENT);
      }
      // cover what sticks out above and below
      drawStatusBar(head, pickAside);
      canvas->fillRect(0, TOP + ROOM, 320, 240 - TOP - ROOM, BLACK);
      for (int index = 0; index < footerButtons; index++) {
        drawFooterButton(4 + index * (312 / footerButtons + 1), 312 / footerButtons - 4, FOOTER[index],
                         pick == pickCount + index);
      }
      showCanvas();
      redraw = false;
    }
    Input input = readInput(clickDown);
    if (wokeByInput(input.used)) {
      waitForRelease(clickDown);
      dragging = scrollCaught = false;
      scrollSpeed = 0;
      continue;
    }
    // end of a scroll, or a touch that stopped one
    if (input.gesture && (dragging || (scrollCaught && input.y >= TOP && input.y < TOP + ROOM))) {
      dragging = scrollCaught = false;
      continue;
    }
    const int NO_ANSWER = -99;
    int answer = NO_ANSWER;
    if (input.typed == KEY_BACKSPACE || input.roll == 'a' || input.gesture == GESTURE_RIGHT) {
      answer = LIST_BACK;
    }
    if (input.roll == 'w' || input.roll == 's') {
      pick = constrain(pick + (input.roll == 'w' ? -1 : 1), 0, lastPick);
      scrollSpeed = 0;
      showPicked();
      redraw = true;
    }
    if (input.gesture == GESTURE_TAP && input.y >= 214) {
      answer = LIST_BACK - constrain((input.x - 2) * footerButtons / 314, 0, footerButtons - 1);
    }
    if (input.gesture == GESTURE_TAP && input.y >= TOP && input.y < TOP + ROOM &&
        (input.y - TOP + (int)position) / PITCH < pickCount) {
      answer = (input.y - TOP + (int)position) / PITCH;
    }
    if (input.clicked || input.typed == KEY_ENTER) {
      answer = pick < pickCount ? pick : LIST_BACK - (pick - pickCount);
    }
    if (answer != NO_ANSWER) {
      dragging = scrollCaught = false;
      scrollSpeed = 0;
      return answer;
    }
  }
}

// =====================================================================================================
// 9  ALERTS: SOUNDS, POP-UPS, ALARMS
// =====================================================================================================

I2SClass speaker;
bool soundReady = false;

// short sine beep, 16 kHz stereo, faded at both ends so it does not click
void playTone(int hz, int duration) {
  int16_t sample[256];
  int samples = 16 * duration;
  for (int done = 0; done < samples;) {
    int filled = 0;
    for (; filled < 128 && done < samples; filled++, done++) {
      sample[2 * filled] = sample[2 * filled + 1] = 4000 * min(1.0f, min(done, samples - done) / 160.0f) *
                                                    sinf(6.2832f * hz * done / 16000);
    }
    speaker.write((const uint8_t *)sample, filled * 4);
  }
}

void playChirp(int firstHz, int secondHz) {
  if (!settings.soundOn || !soundReady) return;
  playTone(firstHz, 110);
  playTone(secondHz, 160);
}

void showAlert(const String &text, int firstHz, int secondHz) {
  toast = text;
  toastUntil = millis() + 8000;
  lastInputAt = millis();
  playChirp(firstHz, secondHz);
}

void playAlarm() {
  playChirp(520, 390);
  playChirp(520, 390);
}

// one line per alarm, the last three
void raiseAlarm(const String &text) {
  alarmText += (alarmText.length() ? "\n" : "") + text;
  int lines = 1;
  for (unsigned index = 0; index < alarmText.length(); index++) {
    lines += alarmText[index] == '\n';
  }
  if (lines > 3) alarmText = alarmText.substring(alarmText.indexOf('\n') + 1);
  // and two reminders, a minute apart
  alarmReminders = 2;
  lastInputAt = millis();
  playAlarm();
}

// has a favourite just become observable?
void checkFavourites() {
  static bool primed = false;
  time_t now = time(nullptr);
  if (!clockOK() || !placeKnown()) return;
  updateNightTable();
  double ra, dec;
  sunPosition(now, ra, dec);
  bool dark = altitudeOf(now, ra, dec) < nightTab.darkLimit;
  String name;
  int count = 0;
  for (int i = 0; i < targetCount; i++) {
    if (targets[i].favourite) {
      Target &target = targets[i];
      if (target.planet) {
        planetPosition(target.planet - 1, now, ra, dec);
        target.ra = ra;
        target.dec = dec;
      }
      bool isUp = dark && altitudeOf(now, target.ra, target.dec) >= settings.minAltitude;
      if (isUp && !target.wasUp && primed) {
        name = target.name;
        count++;
      }
      target.wasUp = isUp;
    }
  }
  primed = true;
  if (count) {
    showAlert(count == 1 ? name + " is up now" : String(count) + " favourites are up now", 660, 990);
  }
}

// dew or clouds within the next hour? Works with the saved forecast too
void checkWeather() {
  static bool dewTold = false, cloudTold = false;
  time_t now = time(nullptr);
  double ra, dec;
  if (!settings.alarmOn || !clockOK() || !placeKnown()) return;
  updateWeatherNow();
  if (!weatherKnown) return;
  // only at night
  sunPosition(now, ra, dec);
  if (altitudeOf(now, ra, dec) > -6) {
    dewTold = cloudTold = false;
    return;
  }
  time_t dewAt = 0, cloudAt = 0;
  float later[WEATHER_VALUES] = {};
  bool dry = true, clear = true;
  for (time_t moment = now; moment <= now + HOUR; moment += 300) {
    if (!readForecast(moment, later)) break;
    float dewGap = later[TEMPERATURE] - later[DEW_POINT];
    if (dewGap < DEW_RISK_GAP && !dewAt) dewAt = moment;
    if (later[CLOUD] >= 60 && !cloudAt) cloudAt = moment;
    dry &= dewGap > 4;
    clear &= later[CLOUD] < 40;
  }
  // the danger has passed: ready to tell it again
  if (dry) dewTold = false;
  if (clear) cloudTold = false;
  // no news when it is cloudy already
  bool tellDew = dewAt && !dewTold;
  bool tellCloud = cloudAt && !cloudTold && weatherNow[CLOUD] < 50;
  if (!tellDew && !tellCloud) return;
  if (tellDew) dewTold = true;
  if (tellCloud) cloudTold = true;
  String dewText = dewAt == now ? String("Dew is likely now") : "Dew likely by " + hourMinute(dewAt);
  if (tellDew) raiseAlarm(dewText + ". Use the heater.");
  if (tellCloud) raiseAlarm("Clouds coming by " + hourMinute(cloudAt));
}

void checkBattery() {
  static int warned = 101;  // the last level that was told
  int percent = batteryPercent(), level = percent <= 10 ? 10 : percent <= 20 ? 20 : 101;
  if (percent > warned + 10) {
    warned = 101;  // charged again
  }
  if (level < warned) {
    warned = level;
    raiseAlarm("Battery " + String(percent) + "%" + (level == 10 ? ", charge it now" : ", getting low"));
  }
}

// =====================================================================================================
// 10  LORA RADIO AND MESH MESSAGES
// =====================================================================================================

// ---- radio ----
// the SX1262 can do 22 dBm; without a region it stays at a careful 10
int loraPower() { return min(22, (int)REGION[settings.loraRegion].maxDbm); }

void IRAM_ATTR onRadioEvent() { radioEvent = true; }

// start receiving; packets that are just beginning are reported too, see hearing()
void listen() {
  hearingSince = 0;
  radio.PhysicalLayer::startReceive(RADIOLIB_SX126X_RX_TIMEOUT_INF,
                                    RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED),
                                    RADIOLIB_IRQ_RX_DEFAULT_MASK, 0);
}

// Is a packet coming in right now? The chip remembers a detection until it is cleared, so pollRadio() calls
// this all the time: otherwise noise from long ago would count as a packet
bool hearing() {
  bool header = radio.checkIrq(RADIOLIB_IRQ_HEADER_VALID) > 0;
  if (!header && radio.checkIrq(RADIOLIB_IRQ_PREAMBLE_DETECTED) <= 0) {
    hearingSince = 0;
    return false;
  }
  if (!hearingSince) hearingSince = stampNow();
  if (millis() - hearingSince <= (header ? 5000UL : 1500UL)) return true;
  // too long for a packet of this app, so it was noise; clearing it does not disturb the receiver
  radio.clearIrq((1UL << RADIOLIB_IRQ_HEADER_VALID) | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED));
  hearingSince = 0;
  return false;
}

// Keeps every hour within the share of time that the region allows, replies included. True when a packet of
// this length may still be sent; spend = it was sent
bool airBudget(uint32_t airMs, bool spend) {
  static float usedMs = 0;
  static uint32_t updatedAt = 0;
  int dutyPercent = REGION[settings.loraRegion].dutyPercent;
  // half the share as a reserve, half flowing back
  usedMs = max(0.0f, usedMs - (millis() - updatedAt) * dutyPercent / 200.0f);
  updatedAt = millis();
  if (spend) usedMs += airMs;
  return usedMs + airMs <= 18000.0f * dutyPercent;  // half an hour's worth: 1 percent is 36 s per hour
}

// at boot and after changing the region or frequency
void startRadio() {
  if (loraReady) {
    radio.clearDio1Action();
    radio.sleep();
    loraReady = false;
  }
  radioEvent = replying = false;
  for (auto &reply : replies) {
    reply.dueAt = 0;
  }
  if (settings.loraMhz <= 0) return;
  ConfigLoRa_t config;  // RadioLib 8 API, values in Hz
  config.frequency = RADIOLIB_UNIT_MEGA_FLT(settings.loraMhz);
  config.bandwidth = 125000;
  // slowest and farthest, like Meshtastic "Long Slow"
  config.spreadingFactor = 12;
  config.codingRate = 8;
  config.syncWord = 0x12;
  config.power = loraPower();
  config.preambleLength = 8;
  radio.tcxoVoltage = Voltage1V8;
  if (radio.begin(config) == RADIOLIB_ERR_NONE) {
    loraReady = true;
    radio.setDio2AsRfSwitch(true);
    radio.setCurrentLimit(140);        // the library allows 60 mA, too little for full power
    radio.setRxBoostedGainMode(true);  // more sensitive receiver for a little more current
    radio.setDio1Action(onRadioEvent);
    listen();
  }
}

// ---- receiving ----
// never trust what comes in over the air
String printable(String text, char replacement) {
  for (unsigned index = 0; index < text.length(); index++) {
    if (text[index] < 32 || text[index] > 126) text[index] = replacement;
  }
  return text;
}

// identifies a message; both sides work it out, so it is not sent along
uint16_t messageTag(const String &packet) {
  uint16_t tag = 5381;
  for (unsigned index = 0; index < packet.length(); index++) {
    tag = tag * 33 ^ (uint8_t)packet[index];
  }
  return tag;
}

void keepMessage(const MeshMessage &message) {
  for (int i = 7; i > 0; i--) {
    inbox[i] = inbox[i - 1];
  }
  inbox[0] = message;
}

// remembers who was heard and returns the slot in peers[]; a new observer replaces the oldest
int notePeer(const String &name, int rssi) {
  int slot = 0;
  for (int index = 1; index < 3; index++) {
    if (peers[index].time < peers[slot].time) slot = index;
  }
  for (int index = 0; index < 3; index++) {
    if (name == peers[index].name) slot = index;
  }
  Peer &peer = peers[slot];
  if (name != peer.name) {
    peer = Peer();
    strlcpy(peer.name, name.c_str(), sizeof(peer.name));
  }
  peer.rssi = rssi;
  peer.time = time(nullptr);
  return slot;
}

// body is "callsign|text"
void handleMessage(const String &body, int rssi) {
  int divider = body.indexOf('|');
  if (divider < 1) return;
  String name = printable(body.substring(0, min(divider, 10)), '?'),
         text = printable(body.substring(divider + 1), ' ');
  int cloud, score, dew;
  float temperature, sensor;
  if (screen != SCREEN_MESH) unreadMessage = true;
  showAlert(name + ": " + (text.startsWith("WX ") ? String("shared a sky report") : text), 880, 1320);
  if (sscanf(text.c_str(), "WX cloud %d score %d temp %f dew %d", &cloud, &score, &temperature, &dew) == 4) {
    // " S11.3" = Seestar sensor, optional
    Peer &peer = peers[notePeer(name, rssi)];
    int sensorAt = text.lastIndexOf(" S");
    peer.hasSky = true;
    peer.cloud = cloud;
    peer.score = score;
    peer.temperature = temperature;
    peer.dew = dew;
    peer.hasSensor = sensorAt > 0;
    if (peer.hasSensor) peer.sensorTemperature = text.substring(sensorAt + 2).toFloat();
  } else {
    if (sscanf(text.c_str(), "Seestar sensor %f", &sensor) == 1) {
      Peer &peer = peers[notePeer(name, rssi)];
      peer.hasSensor = true;
      peer.sensorTemperature = sensor;
    }
    MeshMessage message;
    message.sender = name;
    message.text = text;
    message.rssi = rssi;
    message.time = max(time(nullptr), (time_t)1);
    keepMessage(message);
  }
}

// "SKYA|tag|callsign|rssi": somebody received my message
bool handleAnswer(const String &packet) {
  int nameStart = packet.indexOf('|', 5), levelStart = packet.indexOf('|', nameStart + 1);
  if (nameStart < 0 || levelStart < 0) return false;
  uint16_t tag = strtoul(packet.substring(5, nameStart).c_str(), nullptr, 16);
  String name = printable(packet.substring(nameStart + 1, min(levelStart, nameStart + 11)), '?');
  int level = packet.substring(levelStart + 1).toInt();
  for (auto &message : inbox) {
    if (message.sentAt && message.tag == tag && millis() - message.sentAt < 120000UL) {
      // answered before
      if ((", " + message.receivedBy).indexOf(", " + name + " ") >= 0) return false;
      message.receivedBy += (message.receivedBy.length() ? ", " : "") + name + " " + String(level) + " dBm";
      showToast("Received by " + name + ", " + String(level) + " dBm");
      return true;
    }
  }
  return false;
}

// in one of four random time slots, so that several T-Decks do not answer at once
void queueReply(const String &packet, int rssi) {
  for (auto &reply : replies) {
    if (!reply.dueAt) {
      reply = {messageTag(packet), rssi, 0, (uint32_t)(millis() + 400 + random(4) * 2400 + random(400)) | 1};
      return;
    }
  }
}

// sends a waiting reply in the background, when the channel is free
void sendDueReply() {
  for (auto &reply : replies) {
    if (reply.dueAt && (int32_t)(millis() - reply.dueAt) >= 0) {
      char tag[6];
      snprintf(tag, sizeof(tag), "%04X", reply.tag);
      String answer = String("SKYA|") + tag + "|" + settings.callsign + "|" + String(reply.rssi);
      uint32_t airMs = radio.getTimeOnAir(answer.length()) / 1000;
      if (!airBudget(airMs, false)) {
        reply.dueAt = 0;
        return;
      }
      if (hearing()) {
        reply.dueAt = (millis() + 500 + random(1000)) | 1;
        if (++reply.attempts > 6) reply.dueAt = 0;
        return;
      }
      bool channelFree = radio.scanChannel() == RADIOLIB_CHANNEL_FREE;
      radioEvent = false;
      if (!channelFree) {
        reply.dueAt = (millis() + 1500 + random(1500)) | 1;
        if (++reply.attempts > 6) reply.dueAt = 0;
        listen();
        return;
      }
      reply.dueAt = 0;
      if (radio.startTransmit(answer) == RADIOLIB_ERR_NONE) {
        replying = true;
        replySentAt = millis();
        airBudget(airMs, true);
      } else {
        listen();
      }
      return;
    }
  }
}

// called all the time; true when there is something new to show
bool pollRadio() {
  if (!loraReady) return false;
  // the same signal pin reports the end of sending
  if (replying) {
    if (radioEvent || millis() - replySentAt > 6000) {
      radioEvent = replying = false;
      radio.finishTransmit();
      listen();
    }
    return false;
  }
  if (!radioEvent) {
    // nothing arrived: look for a packet that is just starting, and send a waiting reply
    static uint32_t lookedAt = 0;
    if (millis() - lookedAt > 100) {
      lookedAt = millis();
      hearing();
    }
    sendDueReply();
    return false;
  }
  radioEvent = false;
  String packet;
  bool news = false;
  if (radio.readData(packet) == RADIOLIB_ERR_NONE) {
    int rssi = radio.getRSSI();
    if (packet.startsWith("SKY1|")) {
      handleMessage(packet.substring(5, 60), rssi);
      if (settings.loraTransmit) queueReply(packet, rssi);
      news = true;
    } else if (packet.startsWith("SKYA|")) {
      news = handleAnswer(packet);
    }
  }
  listen();
  return news;
}

// ---- sending ----
// tells on the Mesh screen why nothing can be sent
bool transmitAllowed() {
  if (!loraReady) return false;
  meshNote = settings.loraTransmit ? "" : "Listen only: transmit is off in Setup";
  return settings.loraTransmit;
}

// sends "SKY1|callsign|text" and waits until it is out: long range is slow, 2 to 4 seconds
void sendMessage(const String &text) {
  if (!transmitAllowed()) return;
  String packet = "SKY1|" + settings.callsign + "|" + text;  // no location is sent
  uint32_t sinceLast = millis() - lastTx, airMs = radio.getTimeOnAir(packet.length()) / 1000;
  if (lastTx && sinceLast < 30000) {
    meshNote = "Wait " + String((30000 - sinceLast) / 1000 + 1) + " s before the next message";
    return;
  }

  // let my own reply, or a packet that is just arriving, finish first
  bool waitShown = false;
  for (uint32_t startedAt = millis(); millis() - startedAt < 6000; delay(10)) {
    pollRadio();
    if (!replying && !hearing()) break;
    if (!waitShown) {
      waitShown = true;
      showBusy("Somebody is sending, waiting...");
    }
  }
  toast = "";
  if (!airBudget(airMs, false)) {
    meshNote = "Sending limit of your region reached, try again in a few minutes";
    return;
  }
  if (replying || hearing()) {
    meshNote = "Somebody is sending, try again in a moment";
    return;
  }

  if (radio.scanChannel() != RADIOLIB_CHANNEL_FREE) {
    meshNote = "Channel busy, try again";
  } else {
    showBusy("Sending, " + String(airMs / 1000.0, 1) + " s...");
    int status = radio.transmit(packet);
    lastTx = millis();
    toast = "";
    airBudget(airMs, true);
    if (status != RADIOLIB_ERR_NONE) {
      meshNote = "Send failed";
    } else {
      MeshMessage message;
      message.sender = "You";
      message.text = text.startsWith("WX ") ? String("Sky report") : text;
      message.time = max(time(nullptr), (time_t)1);
      message.tag = messageTag(packet);
      message.sentAt = stampNow();
      keepMessage(message);
      answerDeadline = (millis() + ANSWER_WAIT_MS) | 1;
    }
  }
  radioEvent = false;
  listen();
}

// a fresh reading, not the last one shown
bool readSeestarFresh() {
  showBusy("Asking the Seestar...");
  readSeestar();
  seestarReadAt = stampNow();
  toast = "";
  return seestar.connected;
}

void shareSensorTemperature() {
  if (!transmitAllowed()) return;
  if (!readSeestarFresh()) {
    meshNote = seestar.status;
    return;
  }
  sendMessage("Seestar sensor " + String(seestar.sensorTemperature, 1) + " C");
}

// sky report, with the Seestar's sensor temperature when it is connected
void shareSky() {
  if (!transmitAllowed()) return;
  bool withSensor = wifiLinked() && (seestar.connected || settings.mode == MODE_SEESTAR) &&
                    readSeestarFresh();
  if (!weatherKnown && withSensor) {
    sendMessage("Seestar sensor " + String(seestar.sensorTemperature, 1) + " C");
    return;
  }
  if (!weatherKnown) {
    meshNote = "No weather data yet";
    return;
  }
  String report = "WX cloud " + String((int)(weatherNow[CLOUD] + 0.5)) + " score " + String(nightScore()) +
                  " temp " + String(weatherNow[TEMPERATURE], 1) + " dew " + String(dewLikely() ? 1 : 0);
  // short enough to stay under 4 seconds on the air
  if (withSensor) {
    String sensorText = " S" + String(seestar.sensorTemperature, 1);
    if (report.length() + sensorText.length() > 44) {
      sensorText = " S" + String(seestar.sensorTemperature, 0);
    }
    report += sensorText;
  }
  sendMessage(report);
}

void askQuickMessage() {
  if (!transmitAllowed()) return;
  pickCount = 0;
  pickAside = "";
  String target;
  pickRow[pickCount++] = {"Seestar sensor temperature",
                          seestar.connected ? String(seestar.sensorTemperature, 1) + "\x7f" : String(), -1,
                          false};
  if (lastOpened >= 0) {
    target = String("Look at ") + targets[lastOpened].name;
    pickRow[pickCount++] = {target, "last opened", -1, false};
  }
  int extraRows = pickCount;
  for (int i = 0; i < QUICK_COUNT; i++) {
    pickRow[pickCount++] = {QUICK_TEXT[i], "", -1, false};
  }
  int picked = askFromList("Quick message", 0, nullptr, nullptr, nullptr);
  if (picked < 0) return;
  if (picked == 0) {
    shareSensorTemperature();
  } else {
    sendMessage(picked < extraRows ? target.substring(0, 40) : String(QUICK_TEXT[picked - extraRows]));
  }
}

void askOwnMessage() {
  if (!transmitAllowed()) return;
  String typed = askText("Message", "Everyone nearby can read it, up to 40 characters");
  if (typed.length()) sendMessage(typed.substring(0, 40));
}

// =====================================================================================================
// 11  WI-FI AND THE SEESTAR
// =====================================================================================================

// ---- connection: Full joins the home network, Seestar joins the telescope, Offgrid switches it off ----
void syncClock() { configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com"); }

bool wantWifi() {
  return settings.mode == MODE_SEESTAR || (settings.mode == MODE_FULL && settings.homeSsid.length());
}

bool isSeestar(const String &name) { return name.startsWith("S50") || name.startsWith("S30"); }

String seestarName() { return settings.seestarSsid.length() ? settings.seestarSsid : foundSeestar; }

void startWifi() {
  if (!wantWifi()) return;
  wifiTriedAt = millis();
  wifiAttempts++;
  WiFi.disconnect();
  delay(100);
  if (settings.mode == MODE_FULL) {
    WiFi.begin(settings.homeSsid.c_str(), settings.homePassword.c_str());
  } else if (settings.seestarSsid.length()) {
    WiFi.begin(settings.seestarSsid.c_str(), settings.seestarPassword.c_str());
  } else {
    // runs in the background
    foundSeestar = "";
    seestarScanning = WiFi.scanNetworks(true) != WIFI_SCAN_FAILED;
  }
}

// after the start question and when the mode changes
void applyWifiMode() {
  seestarScanning = wifiWasUp = false;
  wifiAttempts = 0;
  foundSeestar = seestarHost = "";
  seestarReadAt = 0;
  modeChosen = true;
  WiFi.disconnect();
  WiFi.mode(settings.mode == MODE_OFFGRID ? WIFI_OFF : WIFI_STA);
  startWifi();
}

// looks through a finished scan: hotspots are called S50_xxxxxx or S30_xxxxxx
void joinSeestar() {
  int found = WiFi.scanComplete(), bestRssi = -999, seen = 0;
  if (found == WIFI_SCAN_RUNNING) return;
  seestarScanning = false;
  for (int i = 0; i < found; i++) {
    String name = WiFi.SSID(i);
    if (!isSeestar(name)) continue;
    seen++;
    if (WiFi.RSSI(i) > bestRssi) {
      bestRssi = WiFi.RSSI(i);
      foundSeestar = name;
    }
  }
  WiFi.scanDelete();
  wifiTriedAt = millis();
  seestarReadAt = 0;
  if (!foundSeestar.length()) return;
  WiFi.begin(foundSeestar.c_str(), settings.seestarPassword.c_str());
  if (seen > 1) {
    showToast(String(seen) + " Seestars here, using " + foundSeestar);
    draw();
  }
}

// connects again when the link is lost, and gets the time in Full mode
void keepWifiAlive() {
  if (!wantWifi()) {
    return;  // offgrid, or nothing to connect to
  }
  if (seestarScanning) {
    joinSeestar();
    return;
  }
  bool isUp = wifiLinked(), noClock = !clockOK();
  // just connected or just lost
  if (isUp != wifiWasUp) {
    wifiWasUp = isUp;
    wifiTriedAt = millis();
    seestarReadAt = 0;
    if (isUp) {
      wifiAttempts = 0;
      if (internetReady()) syncClock();
    }
    draw();
  } else if (!isUp && millis() - wifiTriedAt > (wifiAttempts < 5 ? 12000UL : 60000UL)) {
    // slower retries after 5, to save battery
    startWifi();
    if (noClock) draw();
  } else if (internetReady() && noClock && millis() - wifiTriedAt > 15000) {
    wifiTriedAt = millis();
    syncClock();
  }
}

String wifiStatusText() {
  if (settings.mode != MODE_FULL) return "The clock is not set";
  if (!settings.homeSsid.length()) return "No Wi-Fi set (see Setup)";
  int status = WiFi.status();
  if (status == WL_CONNECTED) return "Wi-Fi OK, waiting for time";
  String reason = status == WL_NO_SSID_AVAIL    ? "Network not found"
                  : status == WL_CONNECT_FAILED ? "Wi-Fi refused"
                                                : "Connecting";
  return reason + ", try " + String(wifiAttempts);
}

// ---- Seestar, read only: never connect the camera, that stops a running stack ----
// GET, or PUT when there is a body
String httpRequest(const String &url, const String &body = "") {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(800);
  http.setTimeout(2000);
  http.begin(client, "http://" + url);
  if (body.length()) http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  uint32_t askedAt = millis();
  httpCode = body.length() ? http.PUT(body) : http.GET();
  // a closed port answers at once, a missing device runs into the time limit
  connectionRefused = httpCode < 0 && millis() - askedAt < 600;
  String response;
  if (httpCode == 200) response = http.getString();
  http.end();
  return response;
}

// Alpaca discovery; the Seestar answers with port 32323
String discoverSeestar() {
  WiFiUDP udp;
  udp.begin(32228);
  String host;
  for (int attempt = 0; attempt < 2 && !host.length(); attempt++) {
    udp.beginPacket(attempt ? IPAddress(255, 255, 255, 255) : WiFi.broadcastIP(), 32227);
    udp.print("alpacadiscovery1");
    udp.endPacket();
    for (uint32_t askedAt = millis(); millis() - askedAt < 1000 && !host.length(); delay(20)) {
      if (udp.parsePacket()) {
        char answer[80];
        int length = udp.read(answer, 79);
        answer[length > 0 ? length : 0] = 0;
        if (strstr(answer, "32323")) host = udp.remoteIP().toString() + ":32323";
      }
    }
  }
  udp.stop();
  return host;
}

// reads one value; device is "focuser" or "filterwheel" only
bool alpacaGet(const char *device, const char *property, JsonDocument &reply) {
  String base = seestarHost + "/api/v1/" + device + "/0/";
  for (int attempt = 0; attempt < 2; attempt++) {
    String response = httpRequest(base + property + (strchr(property, '?') ? "&" : "?") +
                                  "ClientID=7&ClientTransactionID=" + String(++alpacaTransaction));
    if (httpCode < 0) {  // nobody there
      alpacaError = 0;
      return false;
    }
    if (httpCode == 200 && !deserializeJson(reply, response)) {
      alpacaError = reply["ErrorNumber"].as<int>();
      if (!alpacaError) return true;
    } else {
      alpacaError = httpCode;
    }
    // an error: connect the device first, then try once more
    httpRequest(base + "connected",
                "Connected=true&ClientID=7&ClientTransactionID=" + String(++alpacaTransaction));
  }
  return false;
}

void readSeestar() {
  seestar = SeestarState();
  if (!wifiLinked()) {
    seestar.status = settings.mode == MODE_OFFGRID         ? String("Offgrid: Wi-Fi is off")
                     : settings.mode == MODE_FULL          ? String("No Wi-Fi")
                     : seestarName().length()              ? "Connecting to " + seestarName()
                     : seestarScanning || wifiAttempts < 2 ? String("Looking for the Seestar...")
                                                           : String("No Seestar found (needs 2.4 GHz)");
    return;
  }
  // the hotspot is the telescope
  if (settings.mode == MODE_SEESTAR) {
    IPAddress gateway = WiFi.gatewayIP();
    seestarHost = (gateway[0] ? gateway.toString() : String("10.0.0.1")) + ":32323";
  }
  if (!seestarHost.length()) {
    seestarHost = !settings.seestarAddress.length()          ? discoverSeestar()
                  : settings.seestarAddress.indexOf(':') < 0 ? settings.seestarAddress + ":32323"
                                                             : settings.seestarAddress;
  }
  JsonDocument reply;
  // this is the sensor temperature
  if (seestarHost.length() && alpacaGet("focuser", "temperature", reply)) {
    seestar.connected = true;
    seestar.sensorTemperature = reply["Value"].as<float>();
    if (alpacaGet("focuser", "position", reply)) {
      seestar.focusPosition = reply["Value"].as<long>();
    }
    if (alpacaGet("filterwheel", "position", reply)) seestar.filter = reply["Value"].as<int>();
  } else {
    if (!seestarHost.length()) {
      seestar.status = "Seestar not found";
      seestar.helpHeading = "Is Alpaca switched on?";
    } else if (alpacaError) {
      seestar.status = "The Seestar answered with error " + String(alpacaError);
    } else if (connectionRefused) {
      seestar.status = "Seestar found, Alpaca is off";
      seestar.helpHeading = "Switch on Alpaca";
    } else {
      seestar.status = "No answer from " + seestarHost;
      seestar.helpHeading = "Is Alpaca switched on?";
    }
    seestarHost = "";
  }
}

// ---- known networks: the passwords of the last six are remembered ----
void saveKnownNetworks() {
  Preferences prefs;
  if (!prefs.begin("skynets", false)) return;
  for (int i = 0; i < 6; i++) {
    prefs.putString(("n" + String(i)).c_str(), knownNetwork[i].name);
    prefs.putString(("p" + String(i)).c_str(), knownNetwork[i].password);
  }
  prefs.end();
}

int knownNetworkIndex(const String &name) {
  for (int i = 0; i < 6; i++) {
    if (name.length() && knownNetwork[i].name == name) return i;
  }
  return -1;
}

void rememberNetwork(const String &name, const String &password) {
  if (!name.length()) return;
  int i = knownNetworkIndex(name);
  if (i == 0 && knownNetwork[0].password == password) return;
  if (i < 0) i = 5;
  for (; i > 0; i--) {
    knownNetwork[i] = knownNetwork[i - 1];
  }
  knownNetwork[0] = {name, password};
  saveKnownNetworks();
}

void loadKnownNetworks() {
  Preferences prefs;
  if (prefs.begin("skynets", true)) {
    for (int i = 0; i < 6; i++) {
      knownNetwork[i].name = prefs.getString(("n" + String(i)).c_str(), "");
      knownNetwork[i].password = prefs.getString(("p" + String(i)).c_str(), "");
    }
    prefs.end();
  }
  // networks entered before there was a list
  if (knownNetworkIndex(settings.homeSsid) < 0) {
    rememberNetwork(settings.homeSsid, settings.homePassword);
  }
  if (knownNetworkIndex(settings.seestarSsid) < 0) {
    rememberNetwork(settings.seestarSsid, settings.seestarPassword);
  }
}

// ---- picking a network from what is around ----
void startPickScan() {
  // a running attempt to connect would block the search
  if (!wifiLinked()) WiFi.disconnect();
  WiFi.scanDelete();
  pickScanning = WiFi.scanNetworks(true) != WIFI_SCAN_FAILED;
  pickCount = 0;
  pickAside = "searching...";
  pickEmptyText = pickScanning ? "Looking for networks..." : "The search did not start";
}

// fills the list when the search is done, strongest first; Seestars on top, or last when it is about home
bool pickScanArrived() {
  if (!pickScanning) return false;
  int networks = WiFi.scanComplete();
  if (networks == WIFI_SCAN_RUNNING) return false;
  pickScanning = false;
  pickCount = 0;
  int found = 0, byStrength[23];
  for (int index = 0; index < networks; index++) {
    String name = WiFi.SSID(index);
    if (!name.length()) continue;
    int sameName = -1;
    for (int place = 0; place < found; place++) {
      if (WiFi.SSID(byStrength[place]) == name) sameName = place;
    }
    // several access points can share one name: keep the strongest
    if (sameName >= 0) {
      if (WiFi.RSSI(index) > WiFi.RSSI(byStrength[sameName])) byStrength[sameName] = index;
      continue;
    }
    if (found < 23) byStrength[found++] = index;
  }
  // sort by strength; a Seestar counts as very strong, or as very weak when the home network is wanted
  auto strength = [](int index) {
    return WiFi.RSSI(index) + (!isSeestar(WiFi.SSID(index)) ? 0 : pickForSeestar ? 200 : -200);
  };
  for (int index = 1; index < found; index++) {
    for (int place = index; place > 0 && strength(byStrength[place]) > strength(byStrength[place - 1]);
         place--) {
      int swap = byStrength[place];
      byStrength[place] = byStrength[place - 1];
      byStrength[place - 1] = swap;
    }
  }
  String currentName = pickForSeestar ? settings.seestarSsid : settings.homeSsid;
  int seestars = 0;
  if (pickForSeestar) {
    pickScanIndex[0] = -1;
    pickRow[pickCount++] = {"Automatic", "strongest Seestar", -1, !currentName.length()};
  }
  for (int place = 0; place < found; place++) {
    int index = byStrength[place], rssi = WiFi.RSSI(index);
    String name = WiFi.SSID(index);
    bool seestarHere = isSeestar(name);
    seestars += seestarHere;
    pickScanIndex[pickCount] = index;
    pickRow[pickCount++] = {name,
                            seestarHere                                    ? "Seestar"
                            : knownNetworkIndex(name) >= 0                 ? "saved"
                            : WiFi.encryptionType(index) == WIFI_AUTH_OPEN ? "open"
                                                                           : "",
                            max(1, wifiStrength(rssi)), name == currentName};
  }
  pickAside = pickForSeestar && !seestars ? String("no Seestar seen, 2.4 GHz only")
                                          : String(found) + " found";
  pickEmptyText = "No networks found";
  return true;
}

// up to 12 seconds; true once connected, askCancelled = tapped away
bool waitForConnection(const String &name) {
  drawNotePage("Wi-Fi", "Connecting...\n" + plainText(name) + "\nTap to go on without waiting.");
  showCanvas();
  askCancelled = false;
  for (uint32_t askedAt = millis(); millis() - askedAt < 12000; delay(30)) {
    int x, y;
    pollRadio();
    lastInputAt = millis();
    if (wifiLinked()) return true;
    if (readKey() || readGesture(x, y) == GESTURE_TAP) {
      askCancelled = true;
      return false;
    }
    int status = WiFi.status();
    if (millis() - askedAt > 4000 && (status == WL_CONNECT_FAILED || status == WL_NO_SSID_AVAIL)) {
      return false;
    }
  }
  return false;
}

// stores the choice and, when its mode is running, connects right away
void joinNetwork(bool forSeestar, const String &name, bool openNetwork) {
  int index = knownNetworkIndex(name);
  String password = index >= 0                      ? knownNetwork[index].password
                    : forSeestar && isSeestar(name) ? settings.seestarPassword
                                                    : String();
  if (index < 0 && !openNetwork && !(forSeestar && isSeestar(name))) {
    password = askText("Password", "Password of " + plainText(name));
    if (askCancelled) return;
  }
  for (;;) {
    if (forSeestar) {
      settings.seestarSsid = name;
      settings.seestarPassword = password;
    } else {
      settings.homeSsid = name;
      settings.homePassword = password;
    }
    rememberNetwork(name, password);
    saveSettings();
    if (!modeChosen || settings.mode != (forSeestar ? MODE_SEESTAR : MODE_FULL)) {
      showToast(name + " is saved");
      return;
    }
    applyWifiMode();
    if (waitForConnection(name)) {
      showToast("Connected to " + plainText(name));
      return;
    }
    if (askCancelled) return;
    password = askText("Password", "Could not join. Is the password right? Tap to leave it", password);
    if (askCancelled) return;
  }
}

void askWifiNetwork(bool forSeestar) {
  bool wasOff = !modeChosen || settings.mode == MODE_OFFGRID, wasTrying = !wasOff && !wifiLinked();
  int picked;
  String name;
  bool openNetwork = false;
  // takes over from the search in the background
  pickForSeestar = forSeestar;
  seestarScanning = false;
  if (wasOff) WiFi.mode(WIFI_STA);
  do {
    startPickScan();  // again for every tap on Search
    picked = askFromList(forSeestar ? "Seestar Wi-Fi" : "Home Wi-Fi", 0, "Search", "Type it",
                         pickScanArrived);
  } while (picked == LIST_EXTRA1);
  if (picked >= 0 && pickScanIndex[picked] >= 0) {
    name = WiFi.SSID(pickScanIndex[picked]);
    openNetwork = WiFi.encryptionType(pickScanIndex[picked]) == WIFI_AUTH_OPEN;
  }
  // let a running search end first
  for (uint32_t waitingSince = millis();
       pickScanning && WiFi.scanComplete() == WIFI_SCAN_RUNNING && millis() - waitingSince < 4000;) {
    delay(50);
  }
  pickScanning = false;
  WiFi.scanDelete();
  if (wasOff) WiFi.mode(WIFI_OFF);
  if (picked == LIST_EXTRA2) {
    name = askText("Network name", "For a hidden network");
    if (askCancelled) name = "";
  }
  if (name.length()) {
    joinNetwork(forSeestar, name, openNetwork);
    return;
  }
  if (forSeestar && picked == 0) {
    settings.seestarSsid = "";
    if (modeChosen && settings.mode == MODE_SEESTAR) {
      applyWifiMode();
      return;
    }
  }
  // nothing picked: carry on connecting
  if (wasTrying) {
    wifiAttempts = 0;
    startWifi();
  }
}

// =====================================================================================================
// 12  SETUP ACTIONS, MODES, SETUP() AND LOOP()
// =====================================================================================================

// ---- clock and location ----
void askClockTime() {
  time_t day = (clockOK() ? time(nullptr) : (time_t)forecast.loadedAt) + utcOffsetSeconds();
  struct tm today;
  gmtime_r(&day, &today);
  // today, or the day the forecast was loaded
  bool clockWasUnset = !clockOK();
  char dateText[14] = "";
  if (day > CLOCK_VALID) strftime(dateText, sizeof(dateText), "%Y %m %d ", &today);
  String typed = askText("Set clock",
                         dateText[0] ? "Check the date, then add the time.\nFor example 21 30"
                                     : "Local date and time, for example\n2026 12 26 21 30",
                         dateText);
  if (askCancelled || !typed.length()) return;
  // any separators will do
  for (unsigned i = 0; i < typed.length(); i++) {
    if (!isdigit(typed[i])) typed[i] = ' ';
  }
  struct tm entered = {};
  if (sscanf(typed.c_str(), "%d %d %d %d %d", &entered.tm_year, &entered.tm_mon, &entered.tm_mday,
             &entered.tm_hour, &entered.tm_min) != 5 ||
      entered.tm_year < 2024 || entered.tm_year > 2099 || entered.tm_mon < 1 || entered.tm_mon > 12 ||
      entered.tm_mday < 1 || entered.tm_mday > 31 || entered.tm_hour > 23 || entered.tm_min > 59) {
    drawNotePage("Set clock", "That is not a date\nWrite year, month, day, hour and minute.");
    showCanvas();
    delay(2000);
    return;
  }
  entered.tm_year -= 1900;
  entered.tm_mon--;
  time_t moment = mktime(&entered) - utcOffsetSeconds();
  // the forecast was loaded earlier, so this is the next day
  if (clockWasUnset && typed.startsWith(dateText) && moment < forecast.loadedAt) {
    moment += 86400;
    showToast("After midnight: " + weekdayTime(moment));
  }
  timeval now = {moment, 0};
  settimeofday(&now, nullptr);
  rankedAt = 0;
}

// without internet the time has to come from somewhere else
void askClockSource() {
  Choice card[] = {{"Type it in", "Year, month, day, hour, minute", ""},
                   {"From GPS", "Also sets your location", "T-Deck Plus, or a GPS on the Grove port"},
                   {"Later", "Mesh, Scope and Setup work without a clock", "Press t to set it"}};
  while (!clockOK()) {
    int picked = askChoice("What time is it?", card, 0, 0, false);
    if (picked == 2) return;
    if (picked == 0) {
      askClockTime();
    } else {
      openSetting(SET_LOCATION_GPS);
    }
  }
}

// city-level position from your IP address
bool locateByInternet() {
  if (!internetReady()) {
    locationError = settings.mode == MODE_FULL ? "no Wi-Fi" : "this needs Full mode";
    return false;
  }
  // the second service is asked when the first one fails
  const char *SERVICE_URL[] = {"https://ipwho.is/", "http://ip-api.com/json/?fields=status,lat,lon,offset"};
  for (int service = 0; service < 2; service++) {
    WiFiClientSecure secureClient;
    secureClient.setInsecure();
    WiFiClient plainClient;
    HTTPClient http;
    JsonDocument reply;
    if (service) {
      http.begin(plainClient, SERVICE_URL[service]);
    } else {
      http.begin(secureClient, SERVICE_URL[service]);
    }
    int code = http.GET();
    bool located = code == 200 && !deserializeJson(reply, http.getString()) &&
                   !reply[service ? "lat" : "latitude"].isNull();
    if (located) {
      settings.latitude = reply[service ? "lat" : "latitude"].as<double>();
      settings.longitude = reply[service ? "lon" : "longitude"].as<double>();
      long offset = service ? reply["offset"].as<long>() : reply["timezone"]["offset"].as<long>();
      settings.utcOffset = offset / 3600.0;
    } else {
      locationError = "error " + String(code);
    }
    http.end();
    if (located) return true;
  }
  return false;
}

// 9600, 38400, 115200 and round again
long nextGpsBaud() { return settings.gpsBaud == 9600 ? 38400 : settings.gpsBaud == 38400 ? 115200 : 9600; }

// "3540.80" = 35 degrees and 40.80 minutes
double nmeaDegrees(const String &field) {
  double number = field.toDouble();
  int degrees = number / 100;
  return degrees + (number - degrees * 100) / 60;
}

// $....*HH, HH = all characters in between, XORed
bool nmeaChecksumOK(const String &line) {
  int star = line.indexOf('*');
  if (star < 0) return false;
  uint8_t sum = 0;
  for (int index = 1; index < star; index++) {
    sum ^= line[index];
  }
  return strtol(line.c_str() + star + 1, nullptr, 16) == sum;
}

// module on the Grove port: sets position and clock
String locateByGps() {
  Serial1.begin(settings.gpsBaud, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);
  drawNotePage("GPS", "Waiting for a fix...\nThis can take two minutes. Tap or press a key to stop.");
  showCanvas();
  uint32_t startedAt = millis(), triedAt = startedAt;
  String line;
  bool sentenceSeen = false, located = false;
  while (!located && millis() - startedAt < 120000) {
    int x, y;
    if (readKey() || readGesture(x, y) == GESTURE_TAP) break;
    while (!located && Serial1.available()) {
      char received = Serial1.read();
      if (received != '\n') {
        if (line.length() < 100) line += received;
        continue;
      }
      if (line.startsWith("$")) sentenceSeen = true;
      if (sentenceSeen && line.substring(3, 6) == "RMC" && nmeaChecksumOK(line)) {
        String field[10];
        int fields = 0, fieldStart = 0;
        for (int index = 0; index <= (int)line.length() && fields < 10; index++) {
          if (index == (int)line.length() || line[index] == ',') {
            field[fields++] = line.substring(fieldStart, index);
            fieldStart = index + 1;
          }
        }
        if (fields == 10 && field[2] == "A") {
          settings.latitude = nmeaDegrees(field[3]) * (field[4] == "S" ? -1 : 1);
          settings.longitude = nmeaDegrees(field[5]) * (field[6] == "W" ? -1 : 1);
          struct tm utc = {};
          long hhmmss = field[1].toInt(), ddmmyy = field[9].toInt();
          utc.tm_hour = hhmmss / 10000;
          utc.tm_min = hhmmss / 100 % 100;
          utc.tm_sec = hhmmss % 100;
          utc.tm_mday = ddmmyy / 10000;
          utc.tm_mon = ddmmyy / 100 % 100 - 1;
          utc.tm_year = ddmmyy % 100 + 100;
          timeval now = {mktime(&utc), 0};
          settimeofday(&now, nullptr);
          located = true;
        }
      }
      line = "";
    }
    // silence or gibberish: try the next speed
    if (!sentenceSeen && millis() - triedAt > 4000) {
      settings.gpsBaud = nextGpsBaud();
      Serial1.updateBaudRate(settings.gpsBaud);
      triedAt = millis();
      line = "";
    }
    delay(10);
  }
  Serial1.end();
  rankedAt = 0;
  return located        ? "Position and time set"
         : sentenceSeen ? "No satellite fix yet"
                        : "No GPS data: check wiring";
}

void askPlace() {
  Choice card[] = {{"Type it in", "Latitude and longitude in degrees", "Also check the UTC offset in Setup"},
                   {"GPS", "Also sets the clock", "T-Deck Plus, or a GPS on the Grove port"},
                   {"Wi-Fi", "Finds your town and the UTC offset",
                    internetReady() ? "" : "Only in Full mode, once connected"}};
  int picked = askChoice("Where are you?", card, internetReady() ? 2 : 0, 0, false);
  if (picked) {
    openSetting(picked == 1 ? SET_LOCATION_GPS : SET_LOCATION_WIFI);
    return;
  }
  openSetting(SET_LATITUDE);
  if (!askCancelled) openSetting(SET_LONGITUDE);
}

// ---- observing log ----
// appends a line "when,target,altitude,text" to /log.csv
void askLogEntry(Target &target) {
  String text = askText("Log entry", String("What did you see? ") + target.name);
  if (askCancelled) return;
  text.replace(",", ";");
  time_t now = time(nullptr), local = now + utcOffsetSeconds();
  struct tm localTime;
  gmtime_r(&local, &localTime);
  char when[20];
  strftime(when, 20, "%Y-%m-%d %H:%M", &localTime);
  File file = SD.open("/log.csv", FILE_APPEND);
  bool saved = (bool)file;
  if (saved) {
    file.printf("%s,%s,%.0f,%s\n", when, target.name, altitudeOf(now, target.ra, target.dec), text.c_str());
    file.close();
  }
  showToast(saved ? "Saved to the log" : "No SD card: not saved");
}

// the last 7 entries, newest at the bottom
void showLogPage() {
  String entry[7];
  int entries = 0;
  File file = SD.open("/log.csv");
  while (file && file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    if (line.length()) entry[entries++ % 7] = line;
  }
  if (file) file.close();
  startPage("Observing log", entries ? String(entries) + (entries == 1 ? " entry" : " entries") : String());
  int first = entries > 7 ? entries - 7 : 0;
  // when,target,altitude,text
  for (int index = first; index < entries; index++) {
    int y = 28 + (index - first) * 28;
    const String &line = entry[index % 7];
    int comma1 = line.indexOf(','), comma2 = line.indexOf(',', comma1 + 1),
        comma3 = line.indexOf(',', comma2 + 1);
    canvas->fillRoundRect(2, y, 316, 26, 5, CARD_FILL);
    if (comma1 < 0 || comma2 < 0 || comma3 < 0) {
      drawLabel(8, y + 8, fitText(line, 304, &FONT_LABEL));
      continue;
    }
    drawLabel(8, y + 3, line.substring(comma1 + 1, comma2), WHITE);
    drawLabelRight(312, y + 3, line.substring(comma2 + 1, comma3) + "\x7f   " + line.substring(0, comma1),
                   TEXT_FAINT);
    drawLabel(8, y + 14, fitText(plainText(line.substring(comma3 + 1)), 304, &FONT_LABEL));
  }
  if (!entries) drawMessageCard(66, "Nothing logged yet", "Open a target and tap + Log.");
  drawLabelCentered(160, 228, "Tap or press a key to close", TEXT_FAINT);
  showCanvas();
  lastInputAt = millis();
  for (;;) {
    delay(20);
    pollRadio();
    int x, y;
    bool used = readKey() || readGesture(x, y);
    if (!wokeByInput(used) && used) return;
  }
}

// ---- modes and what they need ----
// everything a mode depends on, with its present state; returns the number of lines
int listModeNeeds(int mode, Need *need) {
  bool active = modeChosen && settings.mode == mode, joined = active && wifiLinked();
  int count = 0;
  Need location = {
      "Location",
      !placeKnown() ? String("not set") : String(settings.latitude, 2) + ", " + String(settings.longitude, 2),
      mode == MODE_FULL ? "Easiest from Wi-Fi, once it is connected"
                        : "Typed in, from GPS, or from Wi-Fi in Full mode",
      !placeKnown() ? NEED_MISSING : NEED_READY, NEED_ASKS_PLACE};
  Need clock = {"Clock",
                clockOK()    ? hourMinute(time(nullptr))
                : modeChosen ? String("not set")
                             : String("asked next"),
                "No internet here: type it in, or use GPS",
                clockOK()    ? NEED_READY
                : modeChosen ? NEED_MISSING
                             : NEED_OPTIONAL,
                SET_CLOCK};
  Need utcOffset = {"UTC offset", String(settings.utcOffset, 1) + " h",
                    mode == MODE_FULL ? "Location from Wi-Fi sets it. Summer time adds 1"
                                      : "Check it when you travel. Summer time adds 1",
                    NEED_READY, SET_UTC_OFFSET};
  Need loraRegion = {"LoRa region", settingValue(SET_LORA_REGION), "Optional: messages to other observers",
                     settings.loraRegion ? NEED_READY : NEED_OPTIONAL, SET_LORA_REGION};
  if (mode == MODE_FULL) {
    need[count++] = {"Home Wi-Fi", settings.homeSsid.length() ? settings.homeSsid : String("not set"),
                     joined ? "Connected" : "Tap to pick from a list. It must be 2.4 GHz",
                     settings.homeSsid.length() ? NEED_READY : NEED_MISSING, SET_HOME_WIFI};
    need[count++] = {"Home password", settings.homePassword.length() ? "****" : "none",
                     "Leave it empty only for an open network",
                     settings.homePassword.length() ? NEED_READY : NEED_OPTIONAL, SET_HOME_PASSWORD};
    need[count++] = location;
    need[count++] = utcOffset;
    need[count++] = {"Seestar IP at home",
                     settings.seestarAddress.length() ? settings.seestarAddress : String("automatic"),
                     "Optional: turn on Station Mode and Alpaca in its app",
                     active && seestar.connected ? NEED_READY : NEED_OPTIONAL, SET_SEESTAR_IP};
    need[count++] = loraRegion;
  } else if (mode == MODE_SEESTAR) {
    need[count++] = {"Seestar Wi-Fi",
                     settings.seestarSsid.length() ? settings.seestarSsid : String("automatic"),
                     joined ? "Connected to " + seestarName()
                            : String(settings.seestarSsid.length()
                                         ? "Tap to pick another. Its name is on the label"
                                         : "Takes the strongest one. Tap to pick yours from a list"),
                     NEED_READY, SET_SEESTAR_WIFI};
    need[count++] = {"Seestar password",
                     settings.seestarPassword == "12345678" ? "factory"
                     : settings.seestarPassword.length()    ? "your own"
                                                            : "none",
                     "Factory: 12345678. Changed it? Type yours here", NEED_READY, SET_SEESTAR_PASSWORD};
    need[count++] = {"2.4 GHz", joined ? "ok" : "in its app",
                     "The T-Deck cannot see the Seestar's 5 GHz Wi-Fi", joined ? NEED_READY : NEED_IN_APP,
                     NEED_NOT_HERE};
    need[count++] = {"Alpaca on", active && seestar.connected ? "ok" : "in its app",
                     "Me > Device Management > Assistive Features",
                     active && seestar.connected ? NEED_READY : NEED_IN_APP, NEED_NOT_HERE};
    need[count++] = clock;
    need[count++] = location;
  } else {
    bool ended = clockOK() && time(nullptr) > forecastEnd();
    need[count++] = clock;
    need[count++] = location;
    need[count++] = utcOffset;
    need[count++] = {"Forecast",
                     !forecast.hours ? String("none")
                     : ended         ? String("ended")
                                     : "until " + weekdayTime(forecastEnd()),
                     "Loads in Full mode. Do that before you leave",
                     forecast.hours && !ended ? NEED_READY : NEED_OPTIONAL, NEED_NOT_HERE};
    need[count++] = loraRegion;
  }
  return count;
}

int countMissingNeeds(int mode) {
  Need need[6];
  int count = listModeNeeds(mode, need), missing = 0;
  for (int i = 0; i < count; i++) {
    missing += need[i].state == NEED_MISSING;
  }
  return missing;
}

void drawNeedMark(int state, int x, int y) {
  if (state == NEED_READY) {
    canvas->fillCircle(x, y, 7, GREEN);
    for (int stroke = 0; stroke < 2; stroke++) {
      canvas->drawLine(x - 4, y + stroke, x - 1, y + 3 + stroke, BLACK);
      canvas->drawLine(x - 1, y + 3 + stroke, x + 4, y - 3 + stroke, BLACK);
    }
  } else if (state == NEED_MISSING) {
    canvas->fillCircle(x, y, 7, RED);
    canvas->fillRect(x - 1, y - 4, 2, 5, WHITE);
    canvas->fillRect(x - 1, y + 3, 2, 2, WHITE);
  } else if (state == NEED_IN_APP) {
    canvas->fillRoundRect(x - 5, y - 8, 10, 16, 2, ACCENT);
    canvas->fillRect(x - 3, y - 6, 6, 10, CARD_FILL);
    canvas->fillRect(x - 1, y + 5, 2, 1, CARD_FILL);
  } else {
    canvas->drawCircle(x, y, 6, TEXT_DIM);
  }
}

// What a mode needs; a line opens its setting. Returns true when "Use this mode" was picked
bool showModeHelp(int mode, bool offerStart) {
  Need need[6];
  int count = listModeNeeds(mode, need), lastPick = count + (offerStart ? 1 : 0),
      pick = offerStart ? lastPick : count;
  bool redraw = true, clickDown = false;
  uint32_t drawnAt = 0;
  // start at the first thing that is missing
  for (int i = count - 1; i >= 0; i--) {
    if (need[i].state == NEED_MISSING) pick = i;
  }
  lastInputAt = millis();
  for (;;) {
    int pitch = min(36, 187 / count);
    // the connection can change while this is open
    if (redraw || (screenPower && millis() - drawnAt > 2000)) {
      listModeNeeds(mode, need);
      int missing = countMissingNeeds(mode);
      startPage((String(MODE_NAME[mode]) + " mode").c_str(),
                missing ? String(missing) + " missing" : String("all set"));
      for (int i = 0; i < count; i++) {
        int y = 27 + i * pitch, middle = y + (pitch - 2) / 2;
        bool isPicked = i == pick;
        drawRow(4, y, 312, pitch - 2, isPicked);
        drawNeedMark(need[i].state, 17, middle);
        drawText(32, middle, need[i].name, WHITE, FONT_BODY);
        drawTextRight(308, middle,
                      fitText(need[i].value, 266 - textWidth(need[i].name, FONT_BODY), FONT_BODY),
                      need[i].settingId == NEED_NOT_HERE ? TEXT_DIM
                      : need[i].state == NEED_MISSING    ? RED
                                                         : ACCENT,
                      FONT_BODY);
        drawLabel(32, middle + 5, need[i].hint, isPicked ? WHITE : TEXT_DIM);
      }
      for (int i = 0; i <= lastPick - count; i++) {
        drawFooterButton(4 + i * 158, offerStart ? 154 : 312,
                         i ? "Use " + String(MODE_NAME[mode]) : String("< Back"), pick == count + i);
      }
      showCanvas();
      redraw = false;
      drawnAt = millis();
    }
    Input input = readInput(clickDown);
    if (input.used) redraw = true;
    int toOpen = -1;
    if (wokeByInput(input.used)) {
      waitForRelease(clickDown);
      continue;
    }
    if (input.typed == KEY_BACKSPACE || input.roll == 'a' || input.gesture == GESTURE_RIGHT) return false;
    if (input.roll == 'w' || input.roll == 's') {
      pick = constrain(pick + (input.roll == 'w' ? -1 : 1), 0, lastPick);
    }
    if (input.gesture == GESTURE_TAP && input.y >= 214) return offerStart && input.x >= 160;
    if (input.gesture == GESTURE_TAP && input.y >= 27 && (input.y - 27) / pitch < count) {
      toOpen = pick = (input.y - 27) / pitch;
    }
    if (input.clicked || input.typed == KEY_ENTER) {
      if (pick >= count) return pick > count;
      toOpen = pick;
    }
    if (toOpen < 0 || need[toOpen].settingId == NEED_NOT_HERE) continue;
    if (need[toOpen].settingId == NEED_ASKS_PLACE) {
      askPlace();
    } else if (need[toOpen].settingId == SET_CLOCK && !clockOK()) {
      askClockSource();
    } else {
      openSetting(need[toOpen].settingId);
    }
    clickDown = false;
    redraw = true;
  }
}

// the question at every start, also reached from Setup; seconds = countdown, see askChoice()
void askMode(bool atStart, int seconds) {
  Choice card[] = {
      {MODE_NAME[MODE_FULL], "Home Wi-Fi: weather, clock and telescope",
       settings.homeSsid.length() ? settings.homeSsid : String("No network set yet: tap ?")},
      {MODE_NAME[MODE_SEESTAR], "The telescope's own Wi-Fi, no internet",
       settings.seestarSsid.length() ? settings.seestarSsid : String("Finds the telescope by itself")},
      {MODE_NAME[MODE_OFFGRID], "Wi-Fi off, saves battery. LoRa keeps working",
       forecast.hours ? "Forecast on board until " + weekdayTime(forecastEnd())
                      : String("No forecast on board yet")}};
  int picked = askChoice(atStart ? "Which mode?" : "Mode", card, settings.mode, seconds, true);
  while (picked >= HELP_PICKED) {
    int mode = picked - HELP_PICKED;
    if (showModeHelp(mode, true)) {
      picked = mode;
      break;
    }
    // may have been filled in on the help page
    if (settings.homeSsid.length()) card[MODE_FULL].line2 = settings.homeSsid;
    if (settings.seestarSsid.length()) card[MODE_SEESTAR].line2 = settings.seestarSsid;
    picked = askChoice(atStart ? "Which mode?" : "Mode", card, mode, 0, true);
  }
  if (atStart || picked != settings.mode) {
    bool changed = picked != settings.mode;
    settings.mode = picked;
    if (changed) saveSettings();
    applyWifiMode();
  }
  if (settings.mode != MODE_FULL && !clockOK()) askClockSource();
}

// ---- actions of the Setup screen ----
// the choices for "Dim after" and "Screen off after"
int nextTimeout(int minutes) {
  int OPTION[] = {1, 2, 5, 10, 0};
  for (int i = 0; i < 5; i++) {
    if (OPTION[i] == minutes) return OPTION[(i + 1) % 5];
  }
  return 1;
}

void askRegion() {
  pickCount = REGION_COUNT;
  pickAside = "full power";
  for (int i = 0; i < REGION_COUNT; i++) {
    pickRow[i] = {
        REGION[i].name,
        i ? String(REGION[i].channel, 1) + " MHz, " + String(min(22, (int)REGION[i].maxDbm)) + " dBm"
          : String(),
        -1, i == settings.loraRegion && (i || settings.loraMhz <= 0)};
  }
  int picked = askFromList("LoRa region", settings.loraRegion, nullptr, nullptr, nullptr);
  if (picked < 0) return;
  settings.loraRegion = picked;
  settings.loraMhz = REGION[picked].channel;
  startRadio();
}

// "35,68" counts as 35.68
double typedNumber(String typed) {
  typed.replace(",", ".");
  return typed.toDouble();
}

// does what a row of the Setup screen is for, and saves the settings
void openSetting(int id) {
  askCancelled = false;
  String typed, result;
  double oldLatitude = settings.latitude, oldLongitude = settings.longitude;
  switch (id) {
    case SET_LOCATION_WIFI:
      drawNotePage("Location", "Looking up...\nThis asks a web service where your internet address is.");
      showCanvas();
      result = locateByInternet() ? String("Set from Wi-Fi") : "Lookup failed, " + locationError;
      break;
    case SET_LOCATION_GPS: result = locateByGps(); break;
    case SET_LATITUDE:
      typed = askText("Latitude", "Degrees, north is positive.\nFor example 35.68");
      if (typed.length()) settings.latitude = constrain(typedNumber(typed), -90.0, 90.0);
      break;
    case SET_LONGITUDE:
      typed = askText("Longitude", "Degrees, east is positive.\nFor example 139.69");
      if (typed.length()) settings.longitude = constrain(typedNumber(typed), -180.0, 180.0);
      break;
    case SET_UTC_OFFSET:
      typed = askText("UTC offset", "Hours from UTC, for example 9 or -4.5");
      if (typed.length()) settings.utcOffset = constrain(typedNumber(typed), -12.0, 14.0);
      break;
    case SET_CLOCK: askClockTime(); break;
    case SET_MIN_ALTITUDE:
      typed = askText("Min altitude", "Degrees above the horizon that count as observable");
      if (typed.length()) settings.minAltitude = constrain(typedNumber(typed), 0.0, 80.0);
      break;
    case SET_BRIGHTNESS:
      settings.brightness = settings.brightness >= 16 ? 4 : settings.brightness / 4 * 4 + 4;
      break;
    case SET_NIGHT_BRIGHTNESS:
      settings.nightBrightness = settings.nightBrightness >= 8 ? 2 : settings.nightBrightness / 2 * 2 + 2;
      break;
    case SET_NIGHT_MODE: nightMode = !nightMode; break;
    case SET_DIM_AFTER: settings.dimMinutes = nextTimeout(settings.dimMinutes); break;
    case SET_OFF_AFTER: settings.offMinutes = nextTimeout(settings.offMinutes); break;
    case SET_HOME_WIFI: askWifiNetwork(false); break;
    case SET_HOME_PASSWORD:
      typed = askText("Home password", "Leave empty for an open network");
      if (!askCancelled) {
        settings.homePassword = typed;
        rememberNetwork(settings.homeSsid, typed);
      }
      break;
    case SET_CALLSIGN:
      typed = askText("Callsign", "Shown to other observers, up to 10 characters", settings.callsign);
      typed.replace("|", "/");
      if (typed.length()) settings.callsign = typed.substring(0, 10);
      break;
    case SET_GPS_BAUD: settings.gpsBaud = nextGpsBaud(); break;
    case SET_LORA_MHZ:
      typed = askText("LoRa MHz", "Only to use another channel than the region's. 0 = off",
                      settings.loraMhz > 0 ? String(settings.loraMhz, 3) : String());
      if (typed.length()) {
        const double HALF_WIDTH = 0.0624;  // of the signal, in MHz
        float mhz = typedNumber(typed);
        const Region &band = REGION[settings.loraRegion];
        if (mhz == 0) {
          settings.loraRegion = 0;
          settings.loraMhz = 0;
          startRadio();
        } else if (settings.loraRegion &&
                   (mhz < band.bandFrom + HALF_WIDTH || mhz > band.bandTo - HALF_WIDTH)) {
          result = "Outside the band\n" + String(band.name) + " is " + String(band.bandFrom, 2) + " to " +
                   String(band.bandTo, 2) + " MHz.";
        } else if (mhz >= 150 && mhz <= 960) {
          settings.loraMhz = mhz;
          startRadio();
        } else {
          result = "Use 150-960 MHz";
        }
      }
      break;
    case SET_LORA_TRANSMIT: settings.loraTransmit = !settings.loraTransmit; break;
    case SET_LOG: showLogPage(); return;
    case SET_SEESTAR_IP:
      typed = askText("Seestar IP", "Only for a Seestar on your home Wi-Fi. Leave empty to find it by itself",
                      settings.seestarAddress);
      if (!askCancelled) {
        settings.seestarAddress = typed;
        seestarHost = "";
      }
      break;
    case SET_SOUND:
      settings.soundOn = !settings.soundOn;
      playChirp(880, 1320);
      break;
    case SET_KEYBOARD_LIGHT: settings.keyboardLightOn = !settings.keyboardLightOn; break;
    case SET_SEESTAR_WIFI: askWifiNetwork(true); break;
    case SET_SEESTAR_PASSWORD:
      typed = askText("Seestar password", "Password of the telescope's Wi-Fi", settings.seestarPassword);
      if (!askCancelled) {
        settings.seestarPassword = typed;
        rememberNetwork(settings.seestarSsid, typed);
      }
      break;
    case SET_LORA_REGION: askRegion(); break;
    case SET_ALARM: settings.alarmOn = !settings.alarmOn; break;
    case SET_MODE: askMode(false, 0); break;
    case SET_MODE_HELP: showModeHelp(settings.mode, false); return;
  }

  // join with the new password
  int modeOfPassword = id == SET_HOME_PASSWORD ? MODE_FULL : id == SET_SEESTAR_PASSWORD ? MODE_SEESTAR : -1;
  if (modeChosen && !askCancelled && settings.mode == modeOfPassword) applyWifiMode();
  updateLights();
  // get a forecast for the new place, the old one stays until then
  if (settings.latitude != oldLatitude || settings.longitude != oldLongitude) {
    weatherTriedAt = 0;
  }
  rankedAt = 0;
  saveSettings();
  lastInputAt = millis();
  if (result.length()) {
    drawNotePage(
        id < SET_LATITUDE ? "Location" : "Setup",
        result + (id >= SET_LATITUDE || !placeKnown()
                      ? String()
                      : "\nSaved: " + String(settings.latitude, 3) + ", " + String(settings.longitude, 3) +
                            (id == SET_LOCATION_GPS ? ". Check the UTC offset too." : "")));
    showCanvas();
    delay(2000);
  }
}

// ---- start and main loop ----
// a web request from deep inside the menus needs more than the usual 8 KB
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

void setup() {
  pinMode(PIN_POWER, OUTPUT);
  digitalWrite(PIN_POWER, HIGH);
  // display, SD card and radio share the SPI bus: nobody is selected yet
  for (int pin : {PIN_DISPLAY_CS, PIN_SD_CS, PIN_RADIO_CS}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
  }
  for (int pin : {PIN_BALL_UP, PIN_BALL_DOWN, PIN_BALL_LEFT, PIN_BALL_RIGHT, PIN_BALL_CLICK}) {
    pinMode(pin, INPUT_PULLUP);
  }
  delay(600);
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  SPI.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI);
  // the touch chip answers at one of two addresses
  for (int address : {0x5D, 0x14}) {
    Wire.beginTransmission((uint8_t)address);
    if (Wire.endTransmission() == 0) {
      touchAddress = address;
      break;
    }
  }
  tft.init(240, 320);
  tft.setSPISpeed(40000000);
  tft.setRotation(3);
  const uint8_t GAMMA_POSITIVE[] = {0xD0, 0, 2, 7, 10, 40, 50, 68, 66, 6, 14, 18, 20, 23},
                GAMMA_NEGATIVE[] = {0xD0, 0, 2, 7, 10, 40, 49, 84, 71, 14, 28, 23, 27, 30};
  // gamma: deeper blacks
  tft.sendCommand(0xE0, GAMMA_POSITIVE, 14);
  tft.sendCommand(0xE1, GAMMA_NEGATIVE, 14);
  // before the backlight goes on, so that night mode survives a restart
  bool configured = loadSettings();
  canvas = new GFXcanvas16(320, 240);
  canvas->setTextWrap(false);
  pinMode(PIN_BACKLIGHT, OUTPUT);
  drawSplash();
  sdReady = SD.begin(PIN_SD_CS, SPI);
  addPlanets();
  int planets = targetCount;
  if (sdReady) {
    loadTargets();
    loadFavourites();
  }
  if (!configured && sdReady) importOldConfig();
  updateLights();
  loadForecast();
  loadKnownNetworks();
  startRadio();
  speaker.setPins(PIN_SPEAKER_BCLK, PIN_SPEAKER_WS, PIN_SPEAKER_DATA);
  soundReady = speaker.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  WiFi.persistent(false);
  // carries on with the last mode after 20 s, say after a restart in the field
  askMode(true, configured ? 20 : 0);
  if (targetCount == planets) {
    showToast(sdReady ? "No targets.csv: planets only" : "No SD card: planets only");
    toastUntil += 5000;
  }
  draw();
}

// the key, tap or trackball move since the last call, 0 = none
char readControls() {
  char pressed = readKey();
  if (pressed && searchTyping && screenPower && !blank && !alarmText.length()) {
    typeInSearch(pressed);
    pressed = 0;
  }
  if (!pressed) pressed = readTouchAsKey();
  scrollOpenList();
  if (char roll = readTrackball()) pressed = roll;

  // trackball button: a click selects, holding it switches the display off and on
  static int lastLevel = HIGH;
  static uint32_t downAt = 0;
  static bool holdHandled = false;
  int level = digitalRead(PIN_BALL_CLICK);
  bool down = level == LOW;
  if (level != lastLevel) {
    lastLevel = level;
    if (down) {
      downAt = millis();
      holdHandled = false;
    } else if (!holdHandled && millis() - downAt > 30) {
      pressed = KEY_ENTER;  // a click counts when the button is let go
    }
  }
  if (down && !holdHandled && millis() - downAt >= 800) {
    holdHandled = true;
    blank = screenPower != POWER_OFF;  // so it also wakes a screen that has timed out
    lastInputAt = millis();
    scrollSpeed = 0;
    if (!blank) draw();
  }
  // ignore input while the display is off or the button is still held
  return blank || (holdHandled && down) ? 0 : pressed;
}

// dims the screen or switches it off when nobody uses it
void updateScreenPower() {
  uint32_t idle = millis() - lastInputAt;
  int wantedPower = POWER_ON;
  if (settings.dimMinutes && idle > settings.dimMinutes * 60000UL) wantedPower = POWER_DIM;
  if (settings.offMinutes && idle > settings.offMinutes * 60000UL) wantedPower = POWER_OFF;
  if (blank) wantedPower = POWER_OFF;
  if (wantedPower != screenPower) {
    screenPower = wantedPower;
    updateLights();
  }
}

void closeDetail() {
  showDetail = false;
  detailPage = DETAIL_CHART;
}

void openScreen(int number) {
  // a tap on the Targets tab closes an open target, and the list stays as it was
  bool closesDetail = screen == SCREEN_TARGETS && number == SCREEN_TARGETS && showDetail;
  screen = number;
  searchTyping = false;
  closeDetail();
  showScoreCard = false;
  seestarReadAt = 0;
  meshNote = "";
  if (screen == SCREEN_TARGETS && clockOK() && placeKnown() && !closesDetail) rankTargets();
}

// everything, planets, faint gems, favourites, and round again
void showNextList() {
  int list = planetOnly ? 1 : faintOnly ? 2 : favOnly ? 3 : 0;
  list = (list + 1) % 4;
  planetOnly = list == 1;
  faintOnly = list == 2;
  favOnly = list == 3;
  searchTyping = false;
  closeDetail();
  rankTargets();
}

void selectTargetRow(int row) {
  if (row >= 0 && row < shownCount) {
    selectedRow = row;
    detailPage = DETAIL_CHART;
    if (showDetail) lastOpened = shown[row];
  }
  keepRowVisible(listScroll[SCROLL_TARGETS], selectedRow);
  scrollSpeed = 0;
}

// Enter: list, chart, facts, and then back and forth between facts and picture
void openTargetOrNextPage() {
  searchTyping = false;
  if (!showDetail) {
    showDetail = true;
    detailPage = DETAIL_CHART;
    lastOpened = shown[selectedRow];
    return;
  }
  int step = detailPage == DETAIL_PICTURE ? -1 : 1;
  detailPage = nextDetailPage(targets[shown[selectedRow]], detailPage, step);
  if (detailPage < 0) closeDetail();
}

void handleTargetsKey(char pressed) {
  if (pressed == ' ' && !showDetail && rankedCount) {
    searchTyping = true;
  } else if (pressed == KEY_BACKSPACE && !showDetail && searchText.length()) {
    searchText = "";
    applySearch();
  } else if (pressed == 'f' && clockOK() && placeKnown()) {
    showNextList();
  }
  if (!shownCount) {
    return;  // the other keys need a target
  }

  Target &target = targets[shown[selectedRow]];
  if (pressed == 'w') {
    selectTargetRow(selectedRow - 1);
  } else if (pressed == 's') {
    selectTargetRow(selectedRow + 1);
  } else if (pressed == KEY_ENTER) {
    openTargetOrNextPage();
  } else if (pressed == KEY_BACKSPACE && showDetail) {
    if (detailPage == DETAIL_CHART) {
      showDetail = false;
    } else {
      detailPage = nextDetailPage(target, detailPage, -1);
    }
  } else if (pressed == '>' && showDetail) {
    int nextPage = nextDetailPage(target, detailPage, 1);
    if (nextPage >= 0) {
      detailPage = nextPage;
    } else if (detailPage != DETAIL_CHART) {
      closeDetail();
    }
  } else if (pressed == 'b') {
    target.favourite = !target.favourite;
    saveFavourites();
  } else if (pressed == 'l') {
    askLogEntry(target);
  }
}

// what a key does; taps and the trackball arrive here as keys too
void handleKey(char pressed) {
  if (pressed == 'a' || pressed == 'd') {  // the next tab to the left or right
    int tab = strchr(TAB_ORDER, '0' + screen) - TAB_ORDER;
    pressed = TAB_ORDER[(tab + (pressed == 'd' ? 1 : 5)) % 6];
  }
  // keys that work on every screen
  if (pressed >= '1' && pressed <= '6') {
    openScreen(pressed - '0');
  } else if (pressed == 'n') {
    nightMode = !nightMode;
    updateLights();
    saveSettings();
  } else if (pressed == 't') {
    if (clockOK()) {
      askClockTime();
    } else {
      askClockSource();
    }
    // keys of one screen
  } else if (screen == SCREEN_TARGETS) {
    handleTargetsKey(pressed);
  } else if (screen == SCREEN_TONIGHT && pressed == 'i') {
    showScoreCard = !showScoreCard;
  } else if (screen == SCREEN_SKY && pressed == 'r') {
    refreshForecast();
  } else if (screen == SCREEN_MESH) {
    if (pressed == 'r') shareSky();
    if (pressed == 'q') askQuickMessage();
    if (pressed == 'm') askOwnMessage();
  } else if (screen == SCREEN_SCOPE && pressed == 'r') {
    seestarReadAt = 0;
    if (!wifiLinked() && !seestarScanning) {
      wifiAttempts = 0;
      startWifi();
    }
  } else if (screen == SCREEN_SETUP) {
    if (pressed == 'w' || pressed == 's') {
      moveSetupSelection(pressed == 'w' ? -1 : 1);
      scrollSpeed = 0;
    } else if (pressed == KEY_ENTER) {
      openSetting(SETUP_ROW[setupSelected]);
    }
  }
}

// everything that happens by itself
void runTimers() {
  // once a minute: alarms, favourites, weather and battery
  static uint32_t minuteAt = 0;
  if (millis() - minuteAt > 60000UL) {
    minuteAt = millis();
    if (alarmText.length() && alarmReminders > 0) {
      alarmReminders--;
      playAlarm();
    }
    checkFavourites();
    checkWeather();
    checkBattery();
    if (toast.length() || alarmText.length()) draw();
  }
  if (toast.length() && (int32_t)(millis() - toastUntil) > 0) {
    toast = "";
    draw();
  }
  // "Waiting for an answer" becomes "No answer"
  if (answerDeadline && (int32_t)(millis() - answerDeadline) > 0) {
    answerDeadline = 0;
    if (screen == SCREEN_MESH) draw();
  }
  // weather: every 30 minutes, or 2 minutes after a failed try
  uint32_t weatherPause = weatherFailed ? 120000UL : 1800000UL;
  if (internetReady() && placeKnown() && (!weatherTriedAt || millis() - weatherTriedAt > weatherPause)) {
    fetchForecast();
    weatherTriedAt = stampNow();
    draw();
  }
  // Seestar: waiting for a telescope that does not answer blocks for a moment, so do that less often
  uint32_t seestarPause = seestar.connected || connectionRefused ? 10000UL : 30000UL;
  if (screen == SCREEN_SCOPE && screenPower && (!seestarReadAt || millis() - seestarReadAt > seestarPause)) {
    readSeestar();
    seestarReadAt = stampNow();
    draw();
  }
  // rank the list again every 10 minutes, while nobody is touching it
  if (screen == SCREEN_TARGETS && !showDetail && !searchTyping && clockOK() && screenPower &&
      millis() - rankedAt > 600000UL && millis() - lastInputAt > 60000UL) {
    rankTargets();
    draw();
  }
  if (screenPower && millis() - lastDraw > 60000) {
    draw();  // the clock and the battery in the status bar
  }
}

void loop() {
  static bool clockSeen = false;
  char pressed = readControls();
  batteryPercent();  // takes a sample every 5 s
  if (clockOK() && !clockSeen) {
    clockSeen = true;
    draw();
  }
  // the first key or tap only confirms an alarm
  if (pressed && screenPower && alarmText.length()) {
    alarmText = "";
    pressed = 0;
    lastInputAt = millis();
    draw();
  }
  if (pollRadio()) draw();
  // rolling up and down does nothing on screens without a list
  bool rolled = pressed == 'w' || pressed == 's';
  if (rolled && screen != SCREEN_TARGETS && screen != SCREEN_SETUP && screenPower) pressed = 0;
  if (pressed) {
    if (!screenPower) {
      pressed = 'p';  // means nothing: this input only wakes the screen
    }
    lastInputAt = millis();
  }
  updateScreenPower();
  if (pressed) {
    handleKey(pressed);
    draw();
  }
  keepWifiAlive();
  runTimers();
  delay(20);
}

// ---- small label font: Adobe Helvetica 8 (screen version), ASCII plus a degree sign at 0x7F ----
// Copyright 1984-1989, 1994 Adobe Systems Incorporated. Copyright 1988, 1994 Digital Equipment Corporation.
// Permission to use, copy, modify, distribute and sell this software and its documentation for any purpose
// and without fee is hereby granted, provided that the above copyright notices appear in all copies and that
// both those copyright notices and this permission notice appear in supporting documentation, and that the
// names of Adobe Systems and Digital Equipment Corporation not be used in advertising or publicity pertaining
// to distribution of the software without specific, written prior permission. Adobe Systems and Digital
// Equipment Corporation make no representations about the suitability of this software for any purpose. It is
// provided "as is" without express or implied warranty.
// clang-format off
const uint8_t LABEL_BITS[] PROGMEM = {
  253,180,40,167,202,249,69,0,35,171,71,20,181,113,0,100,148,104,8,16,22,41,38,98,73,24,150,41,153,192,41,73,
  34,68,137,18,74,80,170,128,33,62,66,0,88,224,128,37,36,164,116,99,24,198,46,117,85,116,66,19,34,31,116,66,
  96,134,46,17,148,169,124,66,122,16,224,134,46,116,97,232,198,46,248,68,66,33,8,116,98,232,198,46,116,99,23,134,
  46,132,64,22,42,34,240,240,136,168,105,18,68,4,31,8,36,214,73,162,105,41,177,0,62,0,16,32,161,68,79,160,
  193,244,99,232,198,62,122,24,32,130,8,94,242,40,97,134,24,188,252,33,248,66,31,252,33,232,66,16,122,24,32,142,
  24,95,134,24,127,134,24,97,255,17,17,17,150,140,169,201,74,49,136,136,136,143,131,143,29,90,178,100,201,199,26,105,
  150,88,227,122,24,97,134,24,94,244,99,232,66,16,121,10,20,40,82,163,62,2,244,99,232,198,49,116,96,224,198,46,
  249,8,66,16,132,134,24,97,134,24,94,131,5,18,36,69,10,8,136,196,82,73,37,81,16,136,68,140,84,69,42,49,
  130,137,17,66,130,4,8,248,68,66,34,31,234,170,176,145,36,137,213,85,112,33,20,168,128,252,144,224,157,41,52,132,
  45,152,199,54,105,136,150,8,91,56,198,109,105,248,150,52,228,68,68,108,227,25,180,46,132,45,152,198,49,191,69,85,
  96,136,154,202,153,255,237,38,76,153,50,64,182,99,24,196,116,99,24,184,182,99,28,218,16,108,227,25,180,33,186,73,
  0,105,97,150,75,164,147,153,153,151,140,84,162,16,147,37,82,162,133,0,138,136,168,196,74,84,163,16,152,241,36,143,
  41,40,146,68,255,192,137,34,146,80,102,96,105,150};
const GFXglyph LABEL_GLYPHS[] PROGMEM = {   // offset, width, height, advance, x, y
  {0,0,0,3,0,0},{0,1,8,3,1,-8},{1,3,2,4,1,-8},{2,6,7,6,0,-7},{8,5,10,6,0,-9},{15,8,8,9,0,-8},{23,6,8,8,1,-8},
  {29,1,2,2,0,-8},{30,3,10,4,0,-8},{34,3,10,4,1,-8},{38,3,3,4,0,-8},{40,5,5,6,0,-6},{44,2,3,3,0,-1},{45,3,1,4,0,-4},
  {46,1,1,3,1,-1},{47,3,8,3,0,-8},{50,5,8,6,0,-8},{55,2,8,6,1,-8},{57,5,8,6,0,-8},{62,5,8,6,0,-8},{67,5,8,6,0,-8},
  {72,5,8,6,0,-8},{77,5,8,6,0,-8},{82,5,8,6,0,-8},{87,5,8,6,0,-8},{92,5,8,6,0,-8},{97,1,6,3,1,-6},{98,2,8,3,0,-6},
  {100,3,5,6,1,-6},{102,4,3,5,0,-5},{104,3,5,6,1,-6},{106,4,8,6,1,-8},{110,10,9,11,0,-8},{122,7,8,7,0,-8},{129,5,8,7,1,-8},
  {134,6,8,8,1,-8},{140,6,8,8,1,-8},{146,5,8,7,1,-8},{151,5,8,6,1,-8},{156,6,8,8,1,-8},{162,6,8,8,1,-8},{168,1,8,3,1,-8},
  {169,4,8,5,0,-8},{173,5,8,7,1,-8},{178,4,8,6,1,-8},{182,7,8,9,1,-8},{189,6,8,8,1,-8},{195,6,8,8,1,-8},{201,5,8,7,1,-8},
  {206,7,9,8,1,-8},{214,5,8,7,1,-8},{219,5,8,7,1,-8},{224,5,8,5,0,-8},{229,6,8,8,1,-8},{235,7,8,7,0,-8},{242,9,8,9,0,-8},
  {251,5,8,7,1,-8},{256,7,8,7,0,-8},{263,5,8,7,1,-8},{268,2,10,3,1,-8},{271,3,8,3,0,-8},{274,2,10,3,0,-8},{277,5,5,6,0,-8},
  {281,6,1,6,0,1},{282,2,2,3,0,-9},{283,5,6,5,0,-6},{287,5,8,6,0,-8},{292,4,6,5,0,-6},{295,5,8,6,0,-8},{300,4,6,5,0,-6},
  {303,4,8,4,0,-8},{307,5,8,6,0,-6},{312,5,8,6,0,-8},{317,1,8,2,0,-8},{318,2,10,2,-1,-8},{321,4,8,5,0,-8},{325,1,8,2,0,-8},
  {326,7,6,8,0,-6},{332,5,6,6,0,-6},{336,5,6,6,0,-6},{340,5,8,6,0,-6},{345,5,8,6,0,-6},{350,3,6,4,0,-6},{353,4,6,5,0,-6},
  {356,3,8,4,0,-8},{359,4,6,5,0,-6},{362,5,6,6,0,-6},{366,7,6,8,0,-6},{372,5,6,6,0,-6},{376,5,8,5,-1,-6},{381,4,6,5,0,-6},
  {384,3,10,3,0,-8},{388,1,10,3,1,-8},{390,3,10,3,0,-8},{394,6,2,7,0,-5},{396,4,4,4,0,-8}};
const GFXfont FONT_LABEL PROGMEM = {(uint8_t *)LABEL_BITS, (GFXglyph *)LABEL_GLYPHS, 0x20, 0x7F, 11};
// clang-format on
