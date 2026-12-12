# Using Proxy setup
There are a few options to connect a melcloud wifi adapter / procon as slave.
The slave works as normal and you are able to control the heatpump via the esp. The older `PAC-WF010-E` is supported as well.

### Custom proxy pcb
- The recommended hardware for running this integration (in both proxy and non-proxy) is the [Asgard PCB](https://github.com/gekkekoe/esphome-ecodan-hp/blob/main/asgard/README.md).

![image](https://github.com/gekkekoe/esphome-ecodan-hp/blob/main/asgard/img/case-pcb.png?raw=true) ![image](https://github.com/gekkekoe/esphome-ecodan-hp/blob/main/asgard/img/case-top.png?raw=true) 

- Alternatively you can use the proxy pcb by
[@fonkse](https://github.com/gekkekoe/esphome-ecodan-hp/discussions/70#discussioncomment-11133291)

Select the `esp32s3-proxy2.yaml` as configuration in `ecodan-esphome.yaml`. Build and flash the firmware.

### Generic esp32 with two pair of RX/TX GPIO. 
I will be using a m5stack atom s3 lite as an example.
Use the following schematics to create the connectors.

![image](https://github.com/gekkekoe/esphome-ecodan-hp/blob/main/img/atoms3-proxy.png?raw=true)

|           | atoms3lite      |              |
|-----------|-----------------|--------------|
|           | grove female    | socket: B05B-PASK-1, connector: ST PAP-05V-S |
|           | pin header      | socket: B05B-PASK-1, connector: ST PAP-05V-S |

We do need to connect the 12v to the slave port.

Select the `esp32s3-proxy.yaml` as configuration in `ecodan-esphome.yaml`. Build and flash the firmware.

### Proxy: Bus Master (MELCloud master or Asgard master)
When a slave (MELCloud adapter, procon) is connected, the `Proxy: Bus Master` select (config entity, restored across reboots) decides who talks to the heat pump. It can be changed at runtime.

- `MELCloud master` (default): the slave is the bus master. Its requests pass through to the heat pump and the esp reads along. The esp sends no service code requests of its own while the slave is present, so they never collide with the slave's traffic; service code sensors (fan speed, compressor starts, ...) then only update when the slave asks for the same codes.
- `Asgard master`: the esp is the only one that talks to the heat pump, one request at a time, and the slave only ever talks to the esp.
  - The esp keeps its own connection, status polling and service codes.
  - Slave reads are answered from the esp's cache (answers up to 120 s old). On a miss the esp asks the heat pump itself and the slave's retry gets the answer (or the slave gets it directly if it is still waiting for it).
  - Slave writes are acknowledged at once, but never written to the heat pump as they are: the esp decodes them (power, operating mode per zone, DHW mode and target, flow target per zone, room target per zone, forced DHW, holiday, prohibit flags, server control, MRC prohibit) and applies them through its own controls, exactly as if they were changed in Home Assistant. A write it cannot decode, or a part of one, is dropped and logged, as is a write with an impossible value (sanity bounds DHW 30-70 C, room 5-30 C, flow 5-75 C, known modes only). Flow target changes are ignored while ODIN owns the flow setpoint. The same write repeated within 2 s is applied once (unless the esp sent a command of its own in between), and slave writes are dropped (logged) while 8 or more of the esp's commands are still waiting to be written.
  - The esp's writes pause all reads and go one at a time; reads resume 2 s after the last write.
  - `Ignore Slave SET cmds` still drops basic and room settings from the slave.

Use `Asgard master` when service code sensors abort with "after 10 retries without valid data" while a slave is connected.

The slave's handshake, connect and keep-alive are always answered by the esp itself, so switching needs no new handshake from the slave. A switch takes effect between two requests; slave writes not yet decoded are dropped.

Default before anything is restored, from the `ecodan` component:

```yaml
ecodan:
  id: ecodan_instance
  uart_id: uart_ecodan
  proxy_mode: asgard_master   # melcloud_master (default) | asgard_master
```

and on proxy boards from the select's initial option:

```yaml
select:
  - id: !extend select_proxy_master
    initial_option: "Asgard master"
```
