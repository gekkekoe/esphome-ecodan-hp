# Home Assistant (Asgard)

Two parts: **1. add the Asgard to Home Assistant** so its entity names come out
the way this guide expects, then **2. configure Auto Adaptive** from those
entities. It assumes the Asgard PCB is installed and flashed — see the
[Asgard Getting Started Guide](manual.md) for the hardware installation and for
what each setting means.

---

## 1 — Add the device to Home Assistant

Home Assistant generates entity IDs **once** when an entity is first discovered and never updates them automatically afterwards. Make sure both settings below are configured **before** adding the device—otherwise the entity IDs won't match this guide or the blueprint YAML and will have to be adjusted manually.

> **Tip 1 — Exclude the area from the entity ID format**  
> Go to **Settings** → **System** → **Entity ID format** and select **Device name and entity name**.  
> Including the area produces `number.woonkamer_ecodan_heatpump_virtual_thermostat_input_z1` instead of `number.ecodan_heatpump_virtual_thermostat_input_z1`, breaking references in the blueprint and automations.

> **Tip 2 — Omit the MAC suffix from the device name**  
> The device name forms the prefix of every entity ID, so name the device **Ecodan heatpump** rather than `Ecodan heatpump a4c138`.

1. Go to **Settings** → **Devices & Services** → **Add Integration** → **ESPHome**, choose **Connect to ESP device**, and select your device (or enter its IP/hostname manually).
2. Open **Settings** → **Devices & Services** → **ESPHome** → your device and verify the entity IDs—for example:
   - `number.ecodan_heatpump_virtual_thermostat_input_z1`
   - `select.ecodan_heatpump_temperature_feedback_source_z1`  
   Confirm there is no area prefix or MAC suffix.
3. If an area or MAC suffix ended up in the entity IDs, correct the setting or device name, **delete** the ESPHome integration entry, and **re-add** the device so Home Assistant regenerates the IDs cleanly. Renaming a device after creation does not rewrite existing entity IDs.

---

## 2 — Configure Auto Adaptive

Everything in this section is configured through the entities Home Assistant
exposes for your Asgard device — no dashboard access required.

| Room Temp Source | Virtual Thermostat: Temp Sensor | Operating Mode |
| :---: | :---: | :---: |
| ![Room source](img/ha-room-source.png) | ![VT source](img/ha-vt-source.png) | ![Operating mode](img/ha-op-mode.png) |

### 2.1 Auto Adaptive settings

1. Set **Auto Adaptive: Room Temp Source** to the source Auto Adaptive should
   read the room temperature from:
   - **Asgard Virtual Thermostat** — uses the R1/R2 relay signal and its room
     temperature (requires R1/R2 wired).
   - **Home Assistant / REST API** — a value you push from Home Assistant (use
     this if R1/R2 is not wired). See [Link Room Temperature](#22--link-room-temperature-r1r2-wired).
   - **Room Thermostat** — the Mitsubishi MRC or wireless thermostat.
2. If you chose **Asgard Virtual Thermostat**, set **Virtual Thermostat: Temp
   Sensor Source**:
   - **Virtual Thermostat Input** — temperature pushed via the REST API or the
     Home Assistant blueprint below.
   - **DS18x20** — a wired Dallas sensor on the Asgard One Wire header.
   - **MRC** — the sensor in the main display. Note the low resolution (0.5 °C);
     use only if you have no other sensor.
3. Set **Operating Mode** to **Heat Flow Temperature**.
4. Turn on the **Auto Adaptive: Enable/Disable** switch.
5. Press **Apply Zone 1**.
6. **Two-zone systems:** repeat steps 1–3 for Zone 2, then press **Apply Zone 2**.

> For cooling, choose **Cool Flow Temperature** instead. For the full meaning of
> every Auto Adaptive number (min/max flow, setpoint bias, smart boost, …) see
> the [Settings — Auto Adaptive section](manual.md#12-settings--auto-adaptive) of the Getting Started Guide.

### 2.2 Link room temperature (R1/R2 wired)

For the Virtual Thermostat to work efficiently, the heat pump needs your actual
room temperature. The easiest way is the provided Home Assistant blueprint,
which keeps any Home Assistant temperature sensor (e.g. a Zigbee/Sonoff sensor)
in sync with the Asgard virtual thermostat.

1. Open the [Blueprints folder](https://github.com/gekkekoe/esphome-ecodan-hp/tree/main/asgard/ha_blueprints)
   in this repository.
2. Follow [setup_sync.md](https://github.com/gekkekoe/esphome-ecodan-hp/blob/main/asgard/ha_blueprints/setup_sync.md)
   and click the button to import the **Sync Virtual Thermostat** blueprint.
3. Create a new automation from the blueprint. Select your room sensor as the
   source and your Asgard device as the destination.

| Create automation | Automation detail |
| :---: | :---: |
| ![Create](ha_blueprints/img/bp-create.png) | ![Create detail](ha_blueprints/img/bp-create-detail.png) |

The blueprint YAML names its entities in full
(`number.ecodan_heatpump_virtual_thermostat_input_z1`) — that is why the two
tips in [section 1](#1--add-the-device-to-home-assistant) matter before you get
here. Prefer to push the temperature yourself (Node-RED, a script, etc.)? Asgard
also exposes a REST API — see the
[REST API section](manual.md#18-rest-api--dashboard-endpoints) of the Getting
Started Guide.

---

## Next steps

- **Short-cycle protection and lockout:** see
  [Settings — Advanced Control](manual.md#14-settings--advanced-control) in the Getting Started Guide.
- **ODIN solver integration:** enable the Solver tab as described in
  [Solver Tab (ODIN)](manual.md#15-solver-tab-odin) of the Getting Started Guide.
