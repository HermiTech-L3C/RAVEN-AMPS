# RAVEN AMPS firmware (Tulpa)

Everything the head does runs as Tulpa code on the main board's RP2040: the screen, the knobs, keys and light rings, the four input channels (level, pan, mute, noise gate), the SGTL5000 EQ and limiter, the TAS5825M power stage and its protection, and the Bluetooth module's controls. The C files here are only Tulpa's RP2040 runtime and hardware layer, copied from `tulpa new --target rp2040`.

| File | What it does |
|---|---|
| `app.rav` | Start-up, the power state machine (Booting, Muted, Playing, Fault, Standby), protection, metering and the 2 ms main loop |
| `ui.rav` | Settings, meters and the four screen pages: MIXER, EQ, GATES, SYSTEM |
| `drivers/ra8875.rav` | 7 inch 800 x 480 screen through the RA8875 (SPI): hardware fills, text, backlight |
| `drivers/sgtl5000.rav` | Codec set-up (I2S master, 12.288 MHz MCLK), five-band EQ, limiter, line out |
| `drivers/tas5825m.rav` | Amplifier: play/Hi-Z, volume, fault reading and clearing, FAULTZ on GPIO2 |
| `drivers/pga4311.rav` | The two daisy-chained PGA4311 level chips that make the routing matrix |
| `drivers/bm83.rav` | BM83 Bluetooth module commands over UART (pair, play/pause, status) |
| `drivers/front.rav` | Encoders, keys and the PCA9685 that lights the rings |
| `tests/test_drivers.rav` | Driver and UI tests for `tulpa test` |

The MCP3008 meter ADC and the PCA9685 use Tulpa's standard drivers (`std/drivers/mcp3008`, `std/drivers/pca9685`).

## Try it on the simulator

```
tulpa check app.rav
tulpa test tests/test_drivers.rav
tulpa run --virtual-time app.rav
```

On the simulator no chips answer, so the head starts, reports `codec not answering` and holds the speakers muted in its Fault state. That is the protection working.

## Build and flash

Needs the Pico SDK 2.x (with tinyusb) and `arm-none-eabi-gcc`.

```
export PICO_SDK_PATH=/path/to/pico-sdk
cmake -B build && cmake --build build
```

This makes `build/raven.uf2`. A prebuilt copy is in `prebuilt/` with its SHA-256.

To flash: connect the rear USB-C port, hold **BOOTSEL** (the white button on the Pico), tap **RESET** (SW2 beside the Pico), let go of BOOTSEL. The board shows up as a drive called RPI-RP2; copy `raven.uf2` onto it. It restarts into RAVEN AMPS.

SWD is on J11 (SWCLK, GND, SWDIO) for a Raspberry Pi Debug Probe.

## Pins (main board rev A)

| GPIO | Signal | GPIO | Signal |
|---|---|---|---|
| 0, 1 | UART0 to Bluetooth | 16, 17 | Encoder 2 B, switch |
| 2, 3 | BT reset, BT MFB | 18, 19 | MENU, BACK keys |
| 4, 5 | I2C0 SDA, SCL | 20 | Amplifier fault (FAULTZ) |
| 6, 7, 8 | Encoder 1 A, B, switch | 21 | HOME key |
| 9 | Encoder 2 A | 22 | Amplifier power-down |
| 10, 11, 12 | SPI1 SCK, MOSI, MISO | 23 | POWER key |
| 13 | Screen CS | 24 | Meter ADC CS |
| 14 | Screen reset | 25 | Status LED |
| 15 | Level chips CS | 26, 27 | BT mode, BT audio mute |
| | | 28 | Screen interrupt |

I2C0 carries the SGTL5000 (0x0A), the TAS5825M (0x4C to 0x4F, found at start-up) and the front board's PCA9685 (0x40).
