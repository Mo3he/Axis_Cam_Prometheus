# Third-party notices

The packaging and app code in this repository is licensed under the BSD 3-Clause
License; bundled upstream components retain their own licenses. The license
texts ship inside every package as `THIRD_PARTY_LICENSES.txt`
(source: [app/THIRD_PARTY_LICENSES.txt](app/THIRD_PARTY_LICENSES.txt)).

## cJSON

- Project: <https://github.com/DaveGamble/cJSON>
- Version: 1.7.18 (`app/cJSON.c`, `app/cJSON.h`).
- License: `MIT`.

## Libraries provided by AXIS OS

GLib, libcurl and the ACAP SDK libraries are linked dynamically from the device
and are not distributed with this package.

## Axis ACAP Native SDK

- Project: <https://developer.axis.com/acap/>
- Used at build time to compile and package the application.

## Trademarks

Prometheus is a registered trademark of The Linux Foundation. Grafana is a
trademark of Grafana Labs. All other product names, logos, and brands are
property of their respective owners. This is an independent community project
and is not affiliated with or endorsed by Axis Communications, The Linux
Foundation or Grafana Labs.
