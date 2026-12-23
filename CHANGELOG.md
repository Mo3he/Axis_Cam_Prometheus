# Changelog

## 0.1.2 - 2026-12-22

- Release 0.1.2.
- **Security:** another website could change the app's settings through the
  browser of somebody who was logged in to the camera. Changes now need the
  header `X-Prometheus-Action`, which other websites can't send. Scripts that change
  settings through `api/` must send it too, with any value.
  The camera's own API can still be misused this way, which Axis
  [can't change](https://www.axis.com/files/faq/Advisory_Cross-Site_Request_Forgery.pdf):
  don't open other websites while logged in as an administrator.
- Update the bundled cJSON to 1.7.19 (hardening fixes from upstream).
- A setting changed through the camera's own API (`param.cgi`) in the moment the
  app starts is now used about 5 seconds later. Before, the app could miss it
  and work with the old value until its next restart.
- New look for the app's page, like Event Engine and the camera's own pages: a
  menu on the left (Status, Settings), light and dark, and a layout for phones.
  All settings and functions are the same.
- The page tells when there is a newer version, with a link to it, and has a
  *Check for updates* button. The browser asks GitHub at most once a day.
- The menu can be reduced to its icons, with the button at the left of the header.
- When the app does not answer, settings go to the camera's own API in the body of the
  request, not in the address, so they can't end up in logs.
- Asked to stop while it was still starting, as right after an update, the app
  could miss that and stop only after up to 90 seconds. It now stops at once.
- After an update, the browser fetches the page's new style and script files by itself.
  Before, it could go on using the old ones, and the page looked wrong until a forced refresh.

## 0.1.1 - 2026-11-29

- README: Prometheus cannot scrape devices that accept Digest authentication
  only (seen on AXIS OS 11.11).
- Starts on AXIS OS 11.11 again: the app used an event API that only exists
  from AXIS OS 12 and stopped at start with "undefined symbol". On OS 11 it now
  falls back to the older API.
- Release 0.1.1.
- Settings can no longer hold a line break, whoever set it (settings page,
  API or `param.cgi`): the app removes it within 30 s. AXIS OS cannot read a
  line break back from a setting, so the next install or upgrade failed,
  AXIS OS removed the app, and installing it again could fail the same way.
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
