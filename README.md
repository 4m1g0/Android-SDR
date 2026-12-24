# Android-sdr

Native SDR receiver for Android with RTL-SDR dongles or a HackRF, based on [web-sdr](../web-sdr). Kotlin and Compose for the interface, C++ for the
radio, the DSP and the audio.

## Status

| Application | State |
|---|---|
| Radio: WFM (stereo, RDS), NFM, AM, USB, LSB | Compared with the Python original on synthetic signals; used with a real RTL-SDR |
| Time machine of the radio (last 5 minutes of the whole band, or from 1 to 120) | Tested on the PC and, with the demo signals, on the phone. A circular file of 0.3 GB a minute: the oldest is overwritten, and it disappears when the radio stops. It writes about 5 MB/s while the radio runs (Settings: minutes, or off) |
| Time line of the analyzer, scanner, maps, sensors, LoRa and calls | On the phone with the demo signals. In memory only, except the recordings of the scanner and the calls |
| Replay of TETRA and DMR calls (clear ones, 10 to 120 minutes) | Tested on the PC and on the phone, **synthetic signals only** |
| Analyzer, scanner (with recordings) | Idem, synthetic signals and demo only. No transcription and no "discover" mode |
| ADS-B | Idem; real aircraft received |
| AIS, TETRA (needs the ETSI codec for voice), DMR | Idem, **synthetic signals only** |
| APRS, radiosondes, LoRa (LoRaWAN, Meshtastic), satellites (map of the orbits, APT, SSTV, LRPT, passes) | Idem, **synthetic signals only** |
| Sensors (rtl_433 25.12) | Compared with rtl_433 on real captures; not with a receiver |
| Antennas: designer with 3D view, cable and noise, field test, my antennas | The calculations and the results of a test, compared with the original; the field test, synthetic signals only |

| Receiver | State |
|---|---|
| RTL-SDR (RTL2832U) | Used |
| HackRF One, Pro and compatible | **Tested only against a simulated radio** (`native/tests/test_hackrf.sh`). Receives at 8 MS/s or more and decimates. No transmission, no RF amplifier, no automatic gain |

The interface is in English, Spanish and Japanese; it follows the phone, or Settings > Applications > Language (Android 13). What the
native code writes is in English and is translated by tables (`NativeText.kt`): the antenna calculator (`native_antenna`), and the ship types, states and
APRS symbols (`native_map`). The rest of the texts of the decoders stay in English.

Tried on a Xiaomi 13T Pro (Android 16) with an R820T dongle.

## Build

Needs JDK 21, and the Android SDK with `platforms;android-37.2`, `build-tools;37.0.0`, `ndk;29.0.14206865` and `cmake;4.1.2`.

```bash
export JAVA_HOME=~/Android/jdk            # local.properties: sdk.dir=<path of the SDK>
./gradlew :app:assembleDebug              # app/build/outputs/apk/debug/app-debug.apk
~/Android/Sdk/platform-tools/adb install -r app/build/outputs/apk/debug/app-debug.apk
python3 native/tetra_codec/fetch.py       # optional, once: TETRA voice. The ETSI codec cannot be distributed, nor an APK that has it
native/tests/run.sh [path to web-sdr]     # tests on the PC; the others in native/tests/test_*.sh, one for each part
native/tests/make_demo_*.py               # recordings with synthetic signals, in build/demo

# Tests on the phone. Not Gradle's connectedAndroidTest: it uninstalls the application, and its recordings with it.
./gradlew :app:assembleDebugAndroidTest && adb install -r -t app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb shell am instrument -w org.androidsdr.app.test/androidx.test.runner.AndroidJUnitRunner
# DecodersTest and the pictures of ScreensTest use build/demo/*.cu8 copied to the folder files of the application, with adb push and run-as cp
# debug builds can be driven from adb: see app/src/debug/java/org/androidsdr/app/DebugReceiver.kt
```

## Structure

```
native/core/           DSP, engine, analyzer, scanner, decoders and demo source: plain C++17, also built on the PC
native/tests/          tests, most of them comparisons with web-sdr
native/ism/            rtl_433 behind the interface of the decoders
native/tetra_codec/    wrapper of the ETSI speech codec (fetched, not included)
native/third_party/    libusb, librtlsdr, libhackrf, mbelib and rtl_433 (versions and changes in its README)
app/src/main/cpp/      RTL-SDR and HackRF sources, AAudio output, JNI
app/src/main/java/     Radio (owner of the receiver), Feeds (what the applications receive), RadioService, MainActivity, ui/
```

Dongle -> USB thread -> ring -> DSP thread -> spectrum lines (read by `SpectrumView`) and audio ring -> AAudio callback. Android does not
let an app enumerate USB devices from C, so Kotlin opens the dongle and passes its file descriptor to librtlsdr or libhackrf.

The audio output is closed after 10 seconds of silence and opened again when there is sound: HyperOS mutes an application in the background whose output
has only carried zeros for a minute, and does not unmute it until it is on screen. Checked with TETRA in the background; not with the screen off.

An application is a `Runner` of the engine. The decoders implement `Decoder` (`decoder.h`): samples in; JSON messages and audio out. `Radio`
polls the messages and gives them to `Feeds`, which the screens observe. Map tiles come from OpenStreetMap and are kept 30 days. Orbits come from CelesTrak,
twice a day by themselves and never more than once in two hours; the requests carry no data of the user. The coastline that is seen without tiles is
Natural Earth's 1:110m (public domain).

## Licence

GPL-3.0-or-later (see `LICENSE`), like web-sdr. The licences of the libraries are in their folders.
