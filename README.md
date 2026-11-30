# Prometheus Exporter ACAP for Axis Cameras

[![Release](https://img.shields.io/github/v/release/Mo3he/Axis_Cam_Prometheus?style=flat)](https://github.com/Mo3he/Axis_Cam_Prometheus/releases)
[![Build](https://github.com/Mo3he/Axis_Cam_Prometheus/actions/workflows/build.yml/badge.svg)](https://github.com/Mo3he/Axis_Cam_Prometheus/actions/workflows/build.yml)
[![License](https://img.shields.io/github/license/Mo3he/Axis_Cam_Prometheus?style=flat)](LICENSE)
[![Super-Linter](https://github.com/Mo3he/Axis_Cam_Prometheus/actions/workflows/super-linter.yml/badge.svg)](https://github.com/Mo3he/Axis_Cam_Prometheus/actions/workflows/super-linter.yml)
[![Sponsor](https://img.shields.io/badge/Sponsor%20My%20Work-EA4AAA?style=flat&logo=github&logoColor=white)](https://github.com/sponsors/Mo3he)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://www.buymeacoffee.com/mo3he)

Exposes the events and sensor data of an Axis camera or sensor as a
[Prometheus](https://prometheus.io/) `/metrics` endpoint: air quality readings,
AXIS Image Health Analytics alarms, AXIS Object Analytics occupancy and line
counts, and every other event the device declares. Prometheus scrapes the
device directly; no broker, bridge or extra software is needed.

**[Visit the Homepage](https://mo3he.github.io/Axis_Cam_Prometheus/)**

> **Disclaimer:** Independent, community-developed ACAP package. Not an official
> Axis product and not affiliated with, endorsed by, or supported by Axis
> Communications AB or The Linux Foundation. Use at your own risk.

> **Notice:** Prometheus is a registered trademark of The Linux Foundation.

## Overview

- **Every event, automatically.** The app reads the device's event catalog and
  subscribes to everything it declares. Stateful events (digital inputs,
  tampering, storage alerts, other apps' events) become 0/1 gauges, numeric
  event data becomes gauges, and every event gets a notification counter. New
  events, such as a scenario added in Object Analytics, are picked up within
  five minutes.
- **Air quality.** AXIS D6310 readings (PM1.0 to PM10.0, CO2, VOC, NOx, AQI,
  temperature, humidity, heat index, humidex) and its alarms get their own
  metric names.
- **Image health.** AXIS Image Health Analytics alarms (block, blur, redirect,
  underexposure, unsuitability) as gauges, with activation counters.
- **Object Analytics.** Occupancy per scenario and class, crossline counts
  (which no event carries), scenario triggers and names.
- **Selection.** The settings page lists the device's events grouped by
  category; uncheck any you do not want.
- **Grafana dashboard** in [docs/grafana-dashboard.json](docs/grafana-dashboard.json).

Values live in memory only; Prometheus is the history. The app uses about
12 MB of memory and negligible CPU.

## Compatibility

| Package | AXIS OS | Architecture | Status |
|---|---|---|---|
| ACAP 4 | 11.11 - 13 | aarch64 | Supported |
| ACAP 4 | 11.11 - 13 | armv7hf | Supported |

Tested on an AXIS P3288-LV (AXIS OS 12.11, with Object Analytics and Image
Health Analytics) and an AXIS D6310 Air Quality Sensor (AXIS OS 13.0). Any
device with event support works; the dedicated metrics appear when the device
or the app that produces them is present.

The app runs as the unprivileged `sdk` user. It does not require root access.

### Tested on

Device tests of v0.1.1 (2026-11-30) on real cameras, by the
[device-test harness](https://github.com/Mo3he/axis-acap-standards/blob/main/STANDARD.md):

| Device | AXIS OS | Architecture | Result |
|---|---|---|---|
| AXIS P7304 Video Encoder | 11.11.238 | armv7hf | passed |
| AXIS P3288-LV Dome Camera | 12.11.77 | aarch64 | passed |
| AXIS D6310 Air Quality Sensor | 13.0.114 | aarch64 | passed |
| AXIS M3098-LV Dome Camera | 13.0.114 | aarch64 | passed |

## Installation

Download the EAP matching the device architecture from the
[Releases page](https://github.com/Mo3he/Axis_Cam_Prometheus/releases), install it
under **Apps -> Add app** and start it. Metrics are available at once; the
defaults export everything useful.

## Configuration

**Apps -> Prometheus Exporter -> Settings** shows the status, a ready-made
scrape config, the event selection and a preview of the current metrics.

| Parameter | Default | Description |
|---|---|---|
| `ExcludedTopics` | see below | Comma-separated event topic prefixes not to export. |
| `AoaInterval` | `15` | Seconds between reads of Object Analytics occupancy and crossline counts. `0` turns them off. |

The default exclusions are `MQTT/Message` (relayed MQTT payloads),
`RecordingConfig`, `Media`, `Device/Log` (audit log entries), `AcapOnvifEvent`
(ONVIF copies of app events) and Object Analytics' internal overlay data.

The settings page reads and writes through the app's own endpoint at
`/local/Prometheus_Exporter/api/settings`, so it works on devices without
`/axis-cgi/param.cgi`. `param.cgi` is used only as a fallback.

## Scraping with Prometheus

Create a device account with the **viewer** role for Prometheus. Viewer can read
`/metrics` but not the app's settings API.

Prometheus only does HTTP basic auth. With the device's default authentication
policy, basic auth is accepted over HTTPS only, so scrape over HTTPS:

```yaml
scrape_configs:
  - job_name: axis
    scheme: https
    tls_config:
      insecure_skip_verify: true # or ca_file: with the device's CA
    metrics_path: /local/Prometheus_Exporter/metrics
    basic_auth:
      username: prometheus
      password: <password>
    static_configs:
      - targets: ["192.168.0.10", "192.168.0.11"]
```

> [!NOTE]
> Prometheus cannot scrape a device that accepts Digest authentication only.
> An AXIS OS 11.11 test device (AXIS P7304) refused Basic auth over both HTTP
> and HTTPS, even with **Authentication policy** set to Basic and Digest and
> after a restart. On such devices, put a reverse proxy that adds Digest
> authentication in front of the device, or scrape with a client that supports
> Digest.

A scrape interval of 15 to 60 seconds is typical. Every scrape returns the
latest value of each series, and the counters keep short events from being
missed between scrapes.

### Grafana

Import [docs/grafana-dashboard.json](docs/grafana-dashboard.json) under
**Dashboards -> New -> Import** and pick your Prometheus data source. It has
rows for air quality, Object Analytics, image health and device events, and a
device selector.

## Metrics

### Air quality (AirQualityMonitor events)

| Metric | Labels | Description |
|---|---|---|
| `axis_air_quality_pm_micrograms_per_cubic_meter` | `sensor`, `size` (`1.0`, `2.5`, `4.0`, `10.0`) | Particulate matter |
| `axis_air_quality_co2_ppm` | `sensor` | CO2 |
| `axis_air_quality_voc_index`, `axis_air_quality_nox_index` | `sensor` | VOC and NOx index |
| `axis_air_quality_index` | `sensor` | Air quality index |
| `axis_air_quality_temperature` | `sensor` | Temperature, in the unit set on the device |
| `axis_air_quality_humidity_percent` | `sensor` | Relative humidity |
| `axis_air_quality_heat_index`, `axis_air_quality_humidex` | `sensor` | Heat index and humidex |
| `axis_air_quality_alarm` | `sensor`, `alarm` (`threshold`, `vaping`, `masking`), `measurement` | 1 while an alarm is active |

Particulate matter is in µg/m³, the unit it is always quoted in, rather than
the base unit grams that `promtool` suggests.

### Image health (AXIS Image Health Analytics)

| Metric | Labels | Description |
|---|---|---|
| `axis_image_health_alarm` | `alarm` (`block`, `blur`, `redirect`, `underexposure`, `unsuitability`, `any`) | 1 while the alarm is active |

### Object Analytics

| Metric | Labels | Description |
|---|---|---|
| `axis_aoa_occupancy` | `scenario`, `class` | Objects of a class in an occupancy area |
| `axis_aoa_occupancy_all` | `scenario` | Objects of any class in an occupancy area |
| `axis_aoa_crossline_count_total` | `scenario`, `class` | Objects counted crossing a counting line (counter) |
| `axis_aoa_crossline_count_all_total` | `scenario` | The same for all classes |
| `axis_aoa_crossline_reset_timestamp_seconds` | `scenario` | When the counts were last reset |
| `axis_aoa_scenario_active` | `scenario` (id or `any`) | 1 while the scenario is triggered |
| `axis_aoa_scenario_info` | `scenario`, `name`, `type` | Scenario names, for joins |
| `axis_aoa_poll_success` | | Whether the last read of the Object Analytics API worked |

Per-class and all-class counts are separate metrics so `sum()` never counts an
object twice. Use `increase(axis_aoa_crossline_count_total[1h])` for hourly
counts; resets of the counts in Object Analytics are handled by `increase()`.

### All events

| Metric | Labels | Description |
|---|---|---|
| `axis_event_state` | `topic`, `field`, source labels | Last state of a boolean event field, 1 or 0 |
| `axis_event_value` | `topic`, `field`, source labels | Last value of a numeric event field |
| `axis_event_notifications_total` | `topic`, source labels | Notifications received since the app started |
| `axis_event_activations_total` | `topic`, source labels | Times a stateful event turned on since the app started |
| `axis_event_last_timestamp_seconds` | `topic`, source labels | When the event was last received |
| `axis_event_topic_info` | `topic`, `name` | Exported topics and their names |

`topic` is the event topic without namespaces, for example `Device/IO/Port`.
Source fields of an event (a port number, a disk id, a sensor name) become
labels in snake_case, for example `port="1"`. Text fields such as object ids
and timestamps are not exported, so the number of series stays bounded.
Events with a dedicated metric above are not repeated as `axis_event_state` or
`axis_event_value`.

### Device and exporter

| Metric | Labels | Description |
|---|---|---|
| `axis_device_info` | `model`, `product`, `serial`, `firmware` | Device identity |
| `axis_exporter_build_info` | `version` | App version |
| `axis_exporter_subscribed_topics` | | Event topics subscribed to |
| `axis_exporter_catalog_last_success_timestamp_seconds` | | When the event catalog was last read |
| `axis_exporter_series_dropped_total` | | Series not created because the 20000 series limit was reached |

Example alert rules:

```yaml
groups:
  - name: axis
    rules:
      - alert: AxisImageHealth
        expr: axis_image_health_alarm{alarm!="any"} == 1
        for: 5m
      - alert: AxisCO2High
        expr: axis_air_quality_co2_ppm > 1200
        for: 10m
      - alert: AxisVaping
        expr: increase(axis_event_activations_total{topic="AirQualityMonitor/Vaping"}[5m]) > 0
```

## Ports & security

- The app opens no ports on the device's external interfaces.
- `/metrics` is served on `127.0.0.1:2216` and published by the device's
  reverse proxy as `/local/Prometheus_Exporter/metrics`, which requires a
  device account with at least the viewer role.
- The settings and status API is served on `127.0.0.1:2215` and published as
  `/local/Prometheus_Exporter/api/`, restricted to `admin`.
- The app reads the event catalog, device identity and Object Analytics counts
  through the device's local VAPIX service account; no credentials are stored.

## How it works

1. On start, and every five minutes, the app reads the device's event catalog
   (`GetEventInstances`) to learn each event's topic, its source fields and its
   data fields.
2. It subscribes to each event that is not excluded. Each notification updates
   the event's series in memory; topics that disappear from the catalog are
   unsubscribed and their series dropped.
3. If Object Analytics is installed, its API is read every `AoaInterval`
   seconds for scenario names, current occupancy and accumulated crossline
   counts.
4. A scrape renders the series in the Prometheus text format.

## Build from source

Docker or Podman is required; the Axis ACAP Native SDK image does the build.

```sh
./build.sh                 # aarch64 and armv7hf into ./releases
ARCHES=aarch64 ./build.sh  # a single architecture
```

### Tests

`tests/run.sh` builds and runs the unit tests on the host (glib required). They
parse event catalogs captured from an AXIS P3288-LV and an AXIS D6310 and check
the metrics produced for air quality, image health, Object Analytics and other
events, the Object Analytics API parsing and the Prometheus text format.

```sh
sh tests/run.sh
```

### CI

Every push builds both architectures and uploads the packages as workflow
artifacts. Releases are cut manually with `workflow_dispatch` and created as
drafts holding the unsigned packages.

## Links

- Releases: <https://github.com/Mo3he/Axis_Cam_Prometheus/releases>
- Issues: <https://github.com/Mo3he/Axis_Cam_Prometheus/issues>
- Prometheus: <https://prometheus.io/>
- ACAP documentation: <https://developer.axis.com/acap/>
- Axis Communications: <https://www.axis.com/>

## License

The packaging and app code in this repository is licensed under BSD 3-Clause
(see [LICENSE](LICENSE)). Bundled upstream components (cJSON) are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
