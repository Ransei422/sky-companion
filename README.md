# Sky Companion

A pocket observing guide for the [LilyGo T-Deck](https://github.com/Xinyuan-LilyGO/T-Deck), the ESP32 handheld with a keyboard and a LoRa radio.

I made it for nights out with Seestar telescope. It can tell when it gets properly dark, what's worth pointing at right now and whether clouds are on the way. It can also message other observers over LoRa, which is handy in places without phone signal.

<table>
  <tr>
    <td><img src="screenshots/tonight.png" width="260" alt="Tonight page with dusk and dawn times, a night score of 49 and the Moon at 54 percent"></td>
    <td><img src="screenshots/targets.png" width="260" alt="List of targets, best ones first, each with a bar for the night"></td>
    <td><img src="screenshots/target.png" width="260" alt="Altitude chart of the Cave Nebula through the night"></td>
  </tr>
  <tr>
    <td><img src="screenshots/sky.png" width="260" alt="Weather page with cloud cover, temperature, wind and a cloud chart for 24 hours"></td>
    <td><img src="screenshots/mesh.png" width="260" alt="Messages and sky reports from two other observers"></td>
    <td><img src="screenshots/scope.png" width="260" alt="Seestar page with sensor temperature, filter and focus position"></td>
  </tr>
</table>

<sub>*These come from a simulator running the real app with made-up weather and friends. On the device it looks the same, just smaller.</sub>

## What's on the screens

**Tonight** has the times for all stages of twilight, the Moon, and a score from 0 to 100 for the night. The score is based on cloud, moonlight and dew, so you can see at a glance whether it's worth packing the car.

**Targets** sorts everything on your list by how good it is right now. High in the sky is good, close to a bright Moon is bad. In the small bars, green means well-placed, yellow means well-placed but the Moon is up, and the white line is now. Open a target to see its chart for the night, your own notes and a picture. Planets are added automatically.

**Sky** is the weather: cloud, temperature, humidity, wind, how close you are to dew, and the clouds for the next 24 hours.

**Mesh** is for messages between T-Decks. You can type one, pick one of 16 ready-made ones when your fingers are cold, or share your sky conditions. When someone's T-Deck receives your message, it answers by itself and you see how strong the signal was.

**Scope** shows the Seestar's sensor temperature, filter and focus position, and tells you if the dew heater is a good idea. It only reads, so it won't move the telescope or interrupt a stack.

**Setup** is everything else.

There's also a red night mode, an alarm when dew or clouds are expected within the hour, a message when one of your favorites has climbed high enough, and an observing log that ends up as a CSV file on the SD card.

<img src="screenshots/night-mode.png" width="320" alt="The Tonight page in red night mode">

## Three modes

<img src="screenshots/modes.png" width="320" align="right" alt="Start screen asking which mode to use: Full, Seestar or Offgrid">

Every time you switch it on, it asks how you want to connect. If you don't answer within 20 seconds, it goes with your last choice.

- **Full** uses your home Wi-Fi. This is where the weather comes from, and the clock sets itself.
- **Seestar** joins the telescope's own Wi-Fi. No internet, but you get the Scope page out in the field.
- **Offgrid** turns Wi-Fi off to save battery.

LoRa works in all three. The forecast is kept for up to three days, so if you start it once in Full mode before leaving home, you'll still have the weather when you're offline.

The `?` next to each mode shows what it needs and what's still missing.

<br clear="right">

## Installing it

You need a T-Deck or T-Deck Plus and a microSD card formatted as FAT32.

1. In the Arduino IDE, install the **esp32** boards by Espressif and choose **LilyGo T-Deck**. The default options are fine.
2. Install these from the Library Manager:
   - RadioLib (version 8 or newer)
   - ArduinoJson (version 7)
   - Adafruit GFX Library
   - Adafruit ST7735 and ST7789 Library
3. Copy what's inside the `sdcard` folder to the root of your SD card.
4. Open `sky_companion/sky_companion.ino` and upload it.

If the upload doesn't start, switch the T-Deck off, hold the trackball down, and switch it on again while still holding. Then upload once more. :)

I build it with esp32 core 4.0.0, RadioLib 8.0.0 and ArduinoJson 7.4.2. (RadioLib 7 won't work).

## First start

1. Tap the `?` next to **Full**, choose your home Wi-Fi and type the password. Then tap **Use Full**.
2. Once it's connected, it asks where you are. Tap that, and in Setup choose **Location from Wi-Fi**.

That's all. The weather loads by itself, and Tonight fills up with your times.

Without Wi-Fi you can type in the location and time, or take both from GPS. The T-Deck Plus has one inside. On the normal T-Deck you can connect a GPS module to the Grove port.

The T-Deck forgets the time when it's switched off, so away from home it will ask you for it (If you don't have the Internet access outside you can use GPS or set it manually).

## Connecting a Seestar

The app talks to the telescope through Alpaca, which is switched off by default. In the Seestar app, go to **Me > Device Management > Assistive Features** and turn it on.

A few things that can save you some time and FAQ questions:

- Do this before you start imaging. Turning on Alpaca stops the tracking.
- It can take two minutes before it answers.
- If it worked yesterday and doesn't today, check the switch again. Some firmware versions don't seem to start it again after a reboot.
- The T-Deck only sees 2.4 GHz Wi-Fi. If the Seestar's network doesn't show up, it's probably on 5 GHz.

At home, you can put the Seestar in Station Mode and use Full mode instead. The T-Deck will look for it on your network.

## Using LoRa

Screw on the antenna first. Transmitting without one can damage the radio.

Then go to **Setup > LoRa region** and pick where you are. This sets the frequency and keeps you within the power and airtime limits there. Transmitting is off until you turn on **LoRa transmit**.

Some things to know:

- It uses its own simple messages, so it won't talk to Meshtastic devices.
- It's tuned for range and not for speed. A message takes 2 to 4 seconds to send, and there's a 30-second pause between them.
- Both sides need **LoRa transmit** switched on, or you won't see that a message has arrived.
- Messages aren't encrypted. Your location is never sent.

## Your own targets

`targets.csv` has one object per line: name, right ascension in hours, declination in degrees, and 1 if it's a faint one (0 if not).

```csv
M31 Andromeda,0.712,41.27,0
IC59 Gamma Cas,0.962,61.08,1
```
It comes with 290 objects predefined with some illustration pictures of objects (not 100% precise image of the object).

*To add notes to a target, put a text file in the `info` folder. The filename is the catalog number without the space, so `M42.txt`, `Sh2-155.txt` or `Abell21.txt`. Write one `Label: value` per line, up to about 15 lines:

```
Object type: Emission nebula
Distance: ~2,400 light-years
FIND: About 3.5° south of Iota Cephei
```

For a picture, add a JPEG or BMP with the same name, like `M42.jpg`. It's shown at 134 x 140 pixels. Bigger ones get shrunk, up to roughly 1000 x 1000, but progressive JPEGs don't work.

## Keys

Touch and the trackball work everywhere, but the keyboard is faster.

| Key | What it does |
| --- | --- |
| `1` to `6` | Jump to a screen |
| `a` `d` | Previous and next screen |
| `w` `s` | Up and down |
| `Enter` / `Backspace` | Open / go back |
| `Space` | Search the targets |
| `f` | Switch lists: all, planets, faint ones, favourites |
| `b` | Add to favourites, or remove |
| `l` | Write a log entry |
| `i` | Where the night score comes from |
| `r` | Refresh the weather, or share your sky on Mesh |
| `m` / `q` | Type a message / pick a quick one |
| `n` | Night mode |
| `t` | Set the clock |

Hold the trackball for a second to switch the display off, and again to switch it back on.

## Good to know

- Your Wi-Fi passwords are stored on the T-Deck without encryption. Keep that in mind if you lend it to someone.
- Sun, Moon and planet positions are accurate enough to find things, but not for timing an occultation.
- The keyboard light settings need LilyGo's keyboard firmware from December 2024 or later (older T-deck won't recognize it).
- For simplicity everything is in one `.ino` file. It's long, but the top explains how it's organized and what to touch when you want to add a setting.

If something breaks, or the frequency for your region is wrong, please open an issue. For LoRa problems, tell me which region you picked.

## Thanks

- Weather data by [Open-Meteo.com](https://open-meteo.com/), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). It's free for noncommercial use.
- Location lookup by [ipwho.is](https://ipwho.is/), with [ip-api.com](https://ip-api.com/) as a backup.
- The LoRa regions and the battery curve follow the [Meshtastic](https://github.com/meshtastic/firmware) firmware.
- [RadioLib](https://github.com/jgromes/RadioLib), [ArduinoJson](https://github.com/bblanchon/ArduinoJson) and the [Adafruit](https://github.com/adafruit/Adafruit-GFX-Library) graphics libraries do much of the hard work.

This is a hobby project. It isn't connected to LilyGo or ZWO.
