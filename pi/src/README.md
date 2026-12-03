# Pi software

```
common/   shared by every program
  util      env config, monotonic time, write_all, log_msg
  serial    UART open (raw 8N1 @ 115200)
gps/      ntrip_rtk: the GNSS service
  main        wires the modules into one poll() loop
  config      settings from the environment (/etc/default/ntrip-rtk)
  nmea        NMEA bytes -> one gps_fix per epoch (checksummed, deduplicated)
  json        gps_fix -> JSON line
  ntrip       non-blocking NTRIP client: RTCM in, GGA out, reconnects
  tcp_server  broadcast TCP server (NMEA and JSON outputs)
tools/    gpscmd: send PAIR/PQTM commands to the receiver
          gpsview: live terminal dashboard for gpsd
can/      can_reader: MCP2222 + MCP2518FD CAN reader
tests/    parser tests on recorded LC29H sentences
```

Each module is a header plus a `.c` file; stateful ones are opaque structs
(`nmea_parser`, `ntrip_client`, `tcp_server`) used only through their functions.

## Build, test, install

```sh
make                      # -> build/ntrip_rtk, gpscmd, gpsview, can_reader
make test
sudo make install && sudo systemctl restart ntrip-rtk
```

## Outputs

| Port | Format |
|---|---|
| `10110` | Raw NMEA from the receiver, unchanged |
| `10111` | JSON Lines, one object per fix (1 Hz) |

```json
{"class":"fix","time":"2026-11-04T20:48:23.000Z","fix":"GPS","quality":1,
 "lat":45.42048427,"lon":-75.68059512,"alt_msl_m":78.309,"geoid_sep_m":-34.148,
 "speed_mps":0.061,"track_deg":109.44,"sats_used":26,"sats_view":29,
 "hdop":1.02,"pdop":1.65,"vdop":1.30,"corr_age_s":null,"caster":"down","rtcm_bytes":0,
 "sats":[{"sys":"GPS","prn":7,"el":56,"az":303,"snr":33,"used":true}, ...]}
```

Unknown values are `null`. `fix` is one of `none`, `GPS`, `DGPS`, `RTK-FIXED`,
`RTK-FLOAT`, `DR`. Try it: `nc <pi> 10111`.

`sats` is always the last key: one entry per satellite in view (merged across
signal bands, strongest SNR kept).

## Dashboard

gpsview reads from gpsd (port 2947), not from ntrip_rtk: gpsd owns the
receiver and applies the RTK corrections, so the dashboard and the car
telemetry (`mcp_main`) can read the GPS at the same time.

```sh
gpsview                                   # on the Pi
ssh -L 2947:localhost:2947 uosm-pi        # from another machine on NetBird
gpsview                                   #   ...then, in a second terminal
```

gpsd listens only on localhost, hence the SSH tunnel for remote viewing.

Shows fix (`none`, `GPS-2D`, `GPS`, `DGPS`, `RTK-FLOAT`, `RTK-FIXED`),
position, altitude, speed/heading, DOPs, gpsd's estimated horizontal/vertical
error (about 0.02 m once RTK is fixed), correction age and a satellite table
(used first, strongest first). Reconnects on its own; `q` quits,
`NO_COLOR=1` disables colours.

The journal gets a status line every `STATUS_INTERVAL` seconds:

```
fix=GPS sats=26 hdop=0.88 rtcm_rx=0B caster=down nmea_clients=0 json_clients=1
```
