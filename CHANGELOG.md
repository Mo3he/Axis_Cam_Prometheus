# Changelog

## Unreleased

- `THIRD_PARTY_LICENSES.txt` is now actually included in the package;
  earlier packages left it out.

## 0.1.0

- Initial release.
- Exports every event the device declares on a Prometheus `/metrics`
  endpoint behind the camera's own login, with per-topic selection in the
  settings page.
- Dedicated metrics for air quality sensors (AXIS D6310), AXIS Image Health
  Analytics and AXIS Object Analytics, including occupancy and crossline
  counts read from the Object Analytics API.
- Grafana dashboard in `docs/grafana-dashboard.json`.
