# Weather Butler

**A proximity-activated, tangible weather companion.**

Weather Butler extends my Module 4 umbrella notification system into an interactive character that responds to a person's presence. An ultrasonic distance sensor detects how close someone is, while an ESP32 retrieves the New York City forecast from Open-Meteo. An animated screen and a rotating umbrella indicate whether to bring an umbrella today.

Created independently by Tiffany Tu for COMS BC3930: Creative Embedded Systems.

## How it works

| Distance (nominal) | Interaction |
| --- | --- |
| Over 50 cm | The butler sleeps; the umbrella rests sideways. |
| 20–50 cm | The butler wakes up, smiles, and invites the viewer closer. |
| Under 20 cm | An animated forecast appears, and the umbrella rotates to the recommendation. |

The distances are approximate because smoothing, hysteresis, and repeated readings stabilize transitions.

The forecast displays the current temperature and weather conditions alongside today's maximum precipitation probability. The physical umbrella is controlled by the latter, not by the current conditions icon.

| Maximum precipitation probability today | Recommendation | Servo angle |
| --- | --- | --- |
| Below 30% | NO UMBRELLA | 0° (upside down) |
| 30–59% | MAYBE BRING ONE | 90° (sideways) |
| 60% or higher | BRING AN UMBRELLA | 180° (upright) |

## Hardware

- LILYGO TTGO T-Display ESP32 (original 1.14-inch, 240 × 135 LCD)
- ELEGOO HC-SR04 ultrasonic distance sensor
- Miuzei MS18 9g micro servo (SG90-style)
- Breadboard, jumper wires, five 220 Ω resistors
- USB-C cable and suitable 5V power source
- 3D-printed enclosure and umbrella servo horn, plus mounting tape

## Circuit

<!-- Add docs/circuit.png after creating the Fritzing diagram and uncomment:
![Fritzing diagram of the Weather Butler circuit](docs/circuit.png)
-->
<img width="837" height="600" alt="wb-circuit" src="https://github.com/user-attachments/assets/d39831e4-0af0-4b4a-9261-8bf2203411e8" />

| Component | Connection |
| --- | --- |
| HC-SR04 VCC | 5V |
| HC-SR04 TRIG | GPIO 25 |
| HC-SR04 ECHO | GPIO 26 through a voltage divider |
| HC-SR04 GND | Common GND |
| Servo orange (signal) | GPIO 27 |
| Servo red (power) | 5V |
| Servo brown (ground) | Common GND |

The HC-SR04's ECHO signal is 5V and must not be connected directly to the ESP32's 3.3V GPIO. I used five 220 Ω resistors in series to create a 440 Ω upper leg and a 660 Ω lower leg:

```text
HC-SR04 ECHO --- 220Ω --- 220Ω ---+--- 220Ω --- 220Ω --- 220Ω --- GND
                                 |
                               GPIO 26
```

The divider reduces a nominal 5V echo to 3V. Connect all grounds together. Disconnect power before wiring. If the servo causes resets or unstable operation, use a suitably rated separate regulated 5V supply for the servo, with common ground; do not tie two independent 5V outputs together.

## Build and run

1. Install Arduino IDE and the Espressif ESP32 board package. Select **ESP32 Dev Module** and the port corresponding to your board.
2. Install **TFT_eSPI**, **ESP32Servo**, and **Arduino_JSON** using Library Manager. In TFT_eSPI's `User_Setup_Select.h`, select `User_Setups/Setup25_TTGO_T_Display.h` for the original LILYGO T-Display instead of the default setup.
3. Wire the circuit as shown above. Open [weather-butler.ino](arduino/weather-butler/weather-butler.ino).
4. Set the Wi-Fi SSID and password for your network. Keep any private Wi-Fi password out of your public repository. The sketch defaults to NYC; change the coordinates and timezone in `WEATHER_URL` for another location.
5. Upload the sketch. Open Serial Monitor at **115200 baud** and verify distance readings and weather data. Approach the sensor to test all three interaction states.
6. Print the [enclosure](cad/Weather-Enclosure-final.stl) and [umbrella horn](cad/UmbrellaServoHorn.stl). Install the sensor with its transducers facing forward and header pins facing up, align the LCD with its window, and mount the servo with its shaft projecting forward. Route USB-C through the side opening. Secure components and check the horn's clearance through its full sweep. Use the servo's 90° rest position to align the horn sideways before testing.

## Testing

In Serial Monitor, send `1`, `2`, or `3` to simulate low, medium, or high precipitation probability. Send `4` for snow, `5` for a clear night, `6` for fog, or `7` for a thunderstorm. Approach the device to reveal the forecast and trigger the servo. Demo data is labeled **DEMO**. Send `L` or press the left T-Display button to return to live weather.

## Implementation

The sketch uses ultrasonic time-of-flight measurements, exponential smoothing, hysteresis, and a three-reading confirmation to prevent rapid state switching. It refreshes weather every ten minutes, retains recently cached forecasts when requests fail, and draws animated, condition-specific artwork using a TFT_eSPI sprite. The servo moves gradually between angles without a blocking sweep loop. This classroom prototype disables TLS certificate verification; a deployed device should use a trusted CA certificate.

## Demo

[Watch the full voice-over demo on YouTube.](https://www.youtube.com/shorts/X1yv-Ufm9Jo)

<!-- Add the actual video or GIF at media/demo.gif and uncomment the next line.
![Weather Butler: sleeping, greeting, and revealing the weather](media/demo.gif)
--><img width="800" height="1422" alt="weather-butler-gif-comp" src="https://github.com/user-attachments/assets/5a6b468d-6103-4fe5-9eba-8a84ea058eb0" />

[Read more about the design and development process on my blog.](https://app.notion.com/p/Final-Project-4374a92f475b80efb4d4d1a3838b7c0d?source=copy_link)

## References

- [Open-Meteo weather API](https://open-meteo.com/en/docs)
- [ELEGOO HC-SR04 ultrasonic sensor tutorial](https://www.elegoo.com/blogs/arduino-projects/elegoo-hc-sr04-ultrasonic-sensor-module-tutorial)
- [Adafruit HC-SR04 pinouts and voltage-divider guidance](https://learn.adafruit.com/ultrasonic-sonar-distance-sensors/pinouts)
- [TFT_eSPI T-Display configuration](https://github.com/Bodmer/TFT_eSPI/blob/master/User_Setups/Setup25_TTGO_T_Display.h)
- [Espressif Arduino ESP32 installation](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html)
