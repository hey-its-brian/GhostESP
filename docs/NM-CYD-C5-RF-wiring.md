# NM-CYD-C5 radio wiring (GhostESP RF build)

Wiring reference for the `NM-CYD-C5` RF build (`scripts/build_nm_cyd_c5_rf.sh`,
`configs/nm_cyd_c5_rf.overlay`). All GPIO numbers are ESP32-C5 GPIOs, checked
against the vendor schematic `SCH_NM-CYD-C5-v1.0.pdf`
(github.com/RockBase-lab/NM-CYD-C5) and the NM-RF-HAT documentation
(github.com/RockBase-lab/NM-RF-HAT).

There are two wirings. The **NM RF Hat** setting (Settings, Display, or
`settings set nm_rf_hat true` on the serial console, then `reboot`) picks which
one the firmware uses.

| Signal                    | Hand-wired (setting OFF) | NM-RF-HAT (setting ON) |
|---------------------------|--------------------------|------------------------|
| SPI MOSI                  | GPIO 7                   | GPIO 7                 |
| SPI MISO                  | GPIO 2                   | GPIO 2                 |
| SPI SCK                   | GPIO 6                   | GPIO 6                 |
| CC1101 CSN                | GPIO 0                   | GPIO 9                 |
| CC1101 GDO0               | GPIO 26                  | GPIO 8                 |
| nRF24 CSN                 | GPIO 13                  | GPIO 9                 |
| nRF24 CE                  | GPIO 14                  | GPIO 8                 |
| PN532 SDA (I2C)           | GPIO 9                   | GPIO 9                 |
| PN532 SCL (I2C)           | GPIO 8                   | GPIO 8                 |
| GPS module TX to ESP RX   | GPIO 4                   | GPIO 4                 |
| GPS module RX from ESP TX | GPIO 5                   | GPIO 5                 |

Hand-wired, every module is connected and powered at the same time. On the hat,
every module shares GPIO 8 and 9, and the hat's DIP switches power **one module
at a time** (1 CC1101, 2 nRF24, 3 PN532, 4 IR, 5 RF433, 6 battery). Only one of
switches 1 to 5 may be on.

## Why these pins

The ESP32-C5 has one general-purpose SPI controller, and this board already
uses it for the display, the touch controller and the SD card. The radios join
that bus (MOSI 7, MISO 2, SCK 6) and only need their own control lines. The
board leaves very few GPIOs free:

| GPIO   | On the board                         | Used here for             |
|--------|--------------------------------------|---------------------------|
| 0      | nothing (module pad only)            | CC1101 CSN                |
| 26     | speaker amplifier input, header P1   | CC1101 GDO0               |
| 13, 14 | native USB D-, D+ (second USB-C)     | nRF24 CSN, CE             |
| 8, 9   | I2C connector CN1, 4.7k pull-ups     | PN532 (and the hat lines) |
| 4, 5   | UART connector P5, 100 ohm in series | GPS                       |

Not usable: 1 (touch CS), 3 (touch IRQ), 10 (SD CS), 11 and 12 (CH340 serial),
23, 24, 25 (display), 27 (RGB LED), 28 (BOOT button).

## Where to pick each signal up

`Pad` is the ESP32-C5-WROOM-1 module pad number from the board schematic.

| GPIO | Connector pin                         | Pad | Notes                               |
|------|---------------------------------------|-----|-------------------------------------|
| 2    | FPC2 pin 1, microSD DAT0              | 4   | SPI MISO                            |
| 6    | FPC2 pin 2, microSD CLK               | 8   | SPI SCK                             |
| 7    | FPC2 pin 3, microSD CMD               | 9   | SPI MOSI                            |
| 0    | none                                  | 6   | solder to the module pad            |
| 26   | P1 pin 3                              | 27  |                                     |
| 13   | FPC2 pin 10                           | 13  | also R35 next to the native USB-C   |
| 14   | FPC2 pin 11                           | 14  | also R34 next to the native USB-C   |
| 9    | CN1 pin 2, FPC2 pin 9                 | 11  |                                     |
| 8    | CN1 pin 3, P1 pin 2, FPC2 pin 7       | 10  |                                     |
| 4    | P5 pin 2, P1 pin 1, FPC2 pin 6        | 17  | ESP receive                         |
| 5    | P5 pin 3, FPC2 pin 8                  | 16  | ESP transmit                        |

Connector pin order (pin 1 first):

- **P5** (UART): 5V, GPIO 4, GPIO 5, GND
- **CN1** (I2C): 3.3V, GPIO 9, GPIO 8, GND
- **P1**: GPIO 4, GPIO 8, GPIO 26, GND
- **FPC2** (12-pin flat cable): GPIO 2, 6, 7, 10, GND, 4, 8, 5, 9, USB D- (13),
  USB D+ (14), GND

## Hand-wired modules

### CC1101, 8-pin (E07-M1101D or generic 2x4)

| Module pin | Name        | Connect to      |
|------------|-------------|-----------------|
| 1          | GND         | GND             |
| 2          | VCC         | 3.3V (never 5V) |
| 3          | GDO0        | GPIO 26         |
| 4          | CSN         | GPIO 0          |
| 5          | SCK         | GPIO 6          |
| 6          | MOSI        | GPIO 7          |
| 7          | MISO (GDO1) | GPIO 2          |
| 8          | GDO2        | not connected   |

### nRF24L01+, 8-pin (also the PA+LNA versions)

| Module pin | Name | Connect to      |
|------------|------|-----------------|
| 1          | GND  | GND             |
| 2          | VCC  | 3.3V (never 5V) |
| 3          | CE   | GPIO 14         |
| 4          | CSN  | GPIO 13         |
| 5          | SCK  | GPIO 6          |
| 6          | MOSI | GPIO 7          |
| 7          | MISO | GPIO 2          |
| 8          | IRQ  | not connected   |

### PN532 (I2C mode)

| Module pin | Connect to                |
|------------|---------------------------|
| VCC        | 3.3V (CN1 pin 1)          |
| GND        | GND (CN1 pin 4)           |
| SDA        | GPIO 9 (CN1 pin 2)        |
| SCL        | GPIO 8 (CN1 pin 3)        |
| IRQ, RSTO  | not connected             |

Set the PN532 board's mode switches to I2C. The board already has pull-ups on
both lines.

### GPS (UART, 9600 baud by default)

| Module pin | Connect to                               |
|------------|------------------------------------------|
| VCC        | 5V (P5 pin 1) or 3.3V, per the module    |
| GND        | GND (P5 pin 4)                           |
| TX         | GPIO 4 (P5 pin 2), the ESP's receive pin |
| RX         | GPIO 5 (P5 pin 3), the ESP's send pin    |

TX and RX cross: the module's TX goes to the ESP's RX.

## Things to know before powering up

- **3.3V only for both radios and the PN532.** The CC1101 and nRF24 are damaged
  by 5V on VCC.
- **Power:** an nRF24 PA+LNA module pulls short current peaks. Put a 10 uF
  capacitor across VCC and GND right at the module.
- **Chip-select pull-ups:** add a 10k resistor from each radio's CSN to 3.3V.
  The firmware parks both CSN lines HIGH early in boot, but the pull-up keeps a
  radio off the shared bus during reset and while flashing.
- **Native USB socket:** with an nRF24 wired to GPIO 13/14, leave the second
  (native) USB-C socket empty and use the CH340 socket for power, flashing and
  the serial console. A computer on the native socket would fight the radio
  lines.
- **Speaker:** GPIO 26 also feeds the speaker amplifier. Unplug the speaker
  when a CC1101 is wired to it, or it will buzz with the radio data.
- **Console:** this build moves the serial console to the CH340 USB-C socket
  (115200 baud), because the stock location (GPIO 4/5) is where the GPS goes.
- **Keep the SPI leads short** (10 cm or less). They share a bus with the
  display.

## Checking the wiring

Run **Radio Test** (Apps, Tools, Radio Test) or type `radiotest` on the serial
console. Each line names the GPIOs it used:

```
RADIOTEST cc1101 PASS ... csn=0 gdo0=26 ... part=0x00 ver=0x14 ...
RADIOTEST nrf24 FAIL ... csn=13 ce=14 ... status=0x00 ...
```

`FAIL` with all-zero or all-0xFF values means the module did not answer at all:
check power, CSN and MISO first.
