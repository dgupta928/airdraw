# AirDraw

A glove that lets you draw in the air. Turn your hand to move the cursor, make a fist to draw, and the picture shows up in a browser over the glove's own WiFi. No app or internet needed.

<!-- DEMO VIDEO GOES HERE -->

![Wiring diagram](docs/wiring.png)

## How it works

1. An MPU-6050 gyro measures how far the hand turned. The ESP32-S3 adds up the motion on the board, so nothing is lost between WiFi packets.
2. A MyoWare 2.0 muscle sensor on the forearm measures the squeeze. A fist puts the pen down.
3. The ESP32-S3 hosts a WiFi network and the web page, and streams sensor data to it over a WebSocket at 50 Hz.
4. A button switches the eraser and colors, and a buzzer sounds when the cursor hits the edge of the canvas.

## Hardware

| Part | Connection |
| --- | --- |
| ESP32-S3 N16R8 dev board | |
| MPU-6050 (GY-521) | SDA GPIO 8, SCL GPIO 9, I2C at 400 kHz |
| MyoWare 2.0 | ENV to GPIO 4, powered from 3.3 V |
| Push button | GPIO 15 to GND, internal pull-up |
| Passive buzzer | GPIO 7 |

The parts are soldered on perfboard. Run it from a power bank, not a laptop, whenever the electrodes are on skin.

## Problems we ran into

- **The first ESP32 browned out when WiFi turned on.** A second board, an ESP32-S3, passed the same test, so we switched to it.
- **The muscle signal jumped by hundreds of counts.** That was 60 Hz hum from wall power. Averaging 33 ms, which is two full mains cycles, cancels it.
- **The pen flickered on and off at the edge of a squeeze.** The pen now goes down at one level and only lifts at a lower one.
- **The cursor went the wrong way depending on how the board sat on the glove.** "Set directions" learns the axes from two hand moves and saves them.
- **The gyro doesn't read zero when it's still.** One axis was off by about 47 degrees per second. It's measured for 2 seconds at startup and subtracted.

## Build and flash

Needs [PlatformIO](https://platformio.org/).

    pio run -t uploadfs   # web page, from data/
    pio run -t upload     # firmware

## Use

1. Power the board and hold it still for 2 seconds until it beeps.
2. Join the WiFi network "AirDraw" and open http://192.168.4.1
3. Press **Set directions** and move your hand right, then up.
4. Press **Calibrate squeeze**, relax until the high beep, then make a fist for 2 seconds.

Glove button: tap for the eraser, double tap for the next color, hold for the color wheel.

No electrodes? Set the squeeze source to Keyboard and hold Space to draw.

## Code

| File | What it does |
| --- | --- |
| `src/config.h` | Pins and tuning numbers |
| `src/imu.*` | MPU-6050 registers, gyro calibration, hand motion |
| `src/emg.*` | Muscle sensor filtering and calibration |
| `src/net.*` | WiFi, web page, WebSocket |
| `src/buzzer.*` | Sounds |
| `src/main.cpp` | Button gestures and the main loop |
| `data/` | The web page, in plain HTML, CSS and JavaScript |

## Limits

- Range and end-to-end delay haven't been measured.
- The WiFi network is open, so anyone nearby can join it.

## Credits

Built by Dhruv Gupta, Rohan Kalavar and Rohan Ranga.
