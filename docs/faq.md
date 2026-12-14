# FAQ: Common Issues

## 1. WIFI: Why does it disconnect on bad signal?

The ESP32 (the hardware running ESPHome) is sensitive to Wi-Fi signal quality. In the context of the Ecodan integration, disconnects on "bad signal" generally happen for the following reasons:

* **Signal Threshold:** If the RSSI (Received Signal Strength Indicator) drops below roughly **-75dBm**, the ESP32 radio struggles to maintain a stable connection. Unlike a phone or laptop, the ESP32 has a smaller antenna and less error-correction capability.
* **Power Save Mode:** By default, ESPHome may try to enter a light sleep/power-save mode to reduce heat and power usage. On a network with a weak signal, the "wake up" packet might be missed, causing the Access Point to drop the client.


**Solution:** 
* Ensure your RSSI is better than -60dBm (closer to zero is better). You may need to reposition the ESP unit outside the metal casing of the heat pump, which acts as a Faraday cage blocking the signal.
* Pin ESP to the nearest Access Point

**Note:** If the ESP cannot connect to the wifi 3 times over a time, it will fallback to Access Point Mode. You need to connect to the ESP hotspot to re-configure the wifi.


## 2. Why does the heat pump cycle (Short Cycling)?

Short cycling occurs when the heat pump turns on and off frequently (e.g., running for only 5-10 minutes). This happens due to a mismatch between the heat pump's **Minimum Output Capacity** and the house's **Heat Demand**.

* **Physics (Mild Weather):** In mild weather (e.g., 12°C outside), your house might only need 1kW of heat to stay warm. If your Ecodan's *minimum* output is 4kW, it produces 4x more heat than needed. The water heats up instantly, hits the target temperature, and the unit shuts down to prevent overheating. Check the Ecodan databook for min output levels for your unit.
* General tips on avoiding short cycles: 
    * The heatpump cycles if the following equation is false: `Output heatpump (kW) <= flow rate / 60 * (feed temp - return temp) * 4.18`
    * Increase flow rate to increase output (via pump speed setting)
    * Increase delta T (via feed temp) to increase output
    * Increase the receiving side by opening more/all circuits. Ensure that the largest circuit is always open. Don't allow small circuits to request demand on their own.
* **Mitigation in this Integration:** The firmware includes **"Short Cycle Mitigation"** and **"Auto Adaptive"** features:
    * It monitors the "Delta" (difference) between the requested flow temp and actual flow temp.
    * If it detects a "High Delta" (rapid rise in temp), it predicts a short cycle is about to happen.
    * It can apply a **"Predictive Boost"** (raising the target temp slightly) to force the unit to run longer and store extra heat in your floor/radiators, effectively using your floor as a battery.
    * If a short cycle is unavoidable, it enforces a **"Lockout"** period where the pump is held off for a set time (e.g., 30 mins) to protect the compressor.
* If your unit is oversized then consider heating in blocks of couple of hours. Turn off heating at night to let the floor cool down.

## 3. Why are some sensors unavailable on my unit?

Outdoor unit sensors are not always available by default. Retrieving them requires service calls which take a long time (~5s) and block other communications. Therefore, I only query a limited set of sensors: `COMPRESSOR_STARTS`, `TH4_DISCHARGE_TEMP`, `TH3_LIQUID_PIPE1_TEMP`, `DISCHARGE_SUPERHEAT`, and `FAN_SPEED`.

Newer FTC7+ systems can also report `TH6_2_PHASE_PIPE_TEMP`, `TH32_SUCTION_PIPE_TEMP`, `TH8_HEAT_SINK_TEMP`, and `SUB_COOL` without requiring service calls. These will be automatically exposed if available.

## 4. How can I monitor logs?

Download/save the [logviewer.html](https://raw.githubusercontent.com/gekkekoe/esphome-ecodan-hp/refs/heads/main/docs/logviewer.html) to your computer locally. Open `logviewer.html` with a browser and connect to the ESP ip. It should stream logging and you will be able to save it to a file.

Asgard users can navigate to `http://esp_ip/dashboard` and click on the Logs tab.

## 5. Why is the force DHW switch not working?

DHW is prohibited by one of the following:
* Hour schedules in MRC/Melcloud
* Server Control is active and DHW prohibited is enabled

## 6. Help, my compilation fails!

Use the pre-built releases. Compiling yourself means you're on the bleeding edge—if it bleeds, you stop the bleeding. I only test and support the pre-built binaries, so toolchain and build errors are yours to debug.

If you can reproduce the issue on a pre-built release, open a discussion and attach the logs.

## 7. I have a question about my installation

My support covers the software, not your heat pump setup itself. Questions about wiring (except Asgard), refrigerant, or general heat pump behavior are best answered by your service manual, your installer, or community forums (and chatbots can help with quick lookups).

Suspect a bug or unexpected behavior caused by this firmware? Open a discussion with your logs attached (see #4), and I'll be happy to investigate.

## 8. I see scary log messages!

Logs are written for me as the developer. You are welcome to read and monitor them, but I don't provide line-by-line explanations of what every log message means.

## 9. Buffer Tanks: Why does the flow temperature rise automatically (AA/Odin), and how do I balance primary vs. secondary?

Short cycling happens when the heat pump delivers more thermal power (kW) into the buffer than the secondary distribution side (underfloor heating, radiators, fan coils) can absorb. Every heatpump as a minimal output kW given a flow temp and ambient temp. Larger units generally have a higher minimal output.

* **What happens when secondary absorption is too low:** The buffer fills up with warm water faster than the heating circuits remove it. Return/buffer temperatures rise quickly, causing the heat pump to hit its target early, stop, and restart shortly after—increasing compressor wear, hurting COP, and wasting energy.
* **Why Asgard raises the flow temperature:** Asgard includes a guard that steps up the target flow temperature when it detects the buffer filling up without enough heat extraction, continuing up to your configured maximum flow temperature or until the buffer is saturated. A longer run at a  higher flow temperature is much healthier for the compressor and overall performance than continuous short cycling.
* **The real solution—balance primary and secondary:** Treat the flow temperature increase as a safeguard, not a permanent fix. Balance the system so that primary heat output is less than or equal to secondary heat absorption:
  * `Primary output (kW) <= Secondary absorption (kW)`
  * Reference thermal power relation: `Power (kW) = flow rate / 60 * (feed temp - return temp) * 4.18` (with flow rate in L/min and temperatures in °C).

**How to balance:**
* **Increase secondary heat absorption:**
  * Increase secondary pump speed so more heat is drawn out of the buffer.
  * Open more (or all) heating zones/circuits so flow is not choked by closed zone valves or room thermostats.
* **Reduce primary heat output:**
  * Tune primary flow rate (via pumpspeed) and $\Delta T$ (via flow temp)
  * Always keep the minimal output kW of your unit in mind when tuning, don't go below it