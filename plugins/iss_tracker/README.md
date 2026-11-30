# ISS Tracker

![ISS Tracker on an 800 × 480 display](screenshots/800x480-crab-app.png)

The International Space Station, live, on a pixel-art map of the world. It moves across the map in
real time with a short fading trail behind it and a dotted track of where it goes next, over a map
that shows which half of the Earth is in night. Beside it: latitude, longitude, altitude and
speed. Below it: when the ISS next passes over your place, how high it climbs, from which
direction, and whether it'll be easy to see. While it's overhead, the card turns into an alert
telling you where to look.

It runs on the display by itself, so the PC can be off.

| | |
| --- | --- |
| ![Overhead](screenshots/480x480-crab-overhead.png) | ![No Wi-Fi](screenshots/320x240-studio-offline.png) |

## What it uses

| | |
| --- | --- |
| Internet | `api.wheretheiss.at`: the position every 5 seconds while the app is on screen, and the orbital elements (TLE) twice a day. Free, no account, no key. The requests carry nothing about you; your place never leaves the display. |
| Storage | The last position (at most every 10 minutes, so it shows straight away next time) and the orbital elements. |
| Settings | The display's own place and 12- or 24-hour clock; a place of its own for displays without one; kilometres or miles; and whether to open by itself when the ISS passes over. |

When there's no Wi-Fi or the service doesn't answer, the station stays where it was last seen,
in grey, and the status line says since when. The next pass keeps working offline: it's worked
out on the display from the stored orbital elements.

## Settings

Home is the place the display already has in the PC app's **Clock & weather** settings, the
one its Weather app uses, and times follow the display's 12- or 24-hour choice. This needs
ClawPal firmware with plugin API 1.1.

On the PC app's Plugins page:

- **Your place**: used only when the display has no place set; the name shown in "Next pass
  over …".
- **Latitude** and **longitude**: decimal degrees, north and east positive (Warsaw is 52.23, 21.01;
  New York is 40.71, -74.01). Find yours on any map: in most map apps, a long press shows them.
- **Units**: kilometres or miles.
- **Open by itself when the ISS passes over**: it comes to the front as a pass begins. Once
  you've trusted it, the display starts it in the background a few seconds after it starts up.

## How it works (a guided tour of the code)

The code is written to be read, with comments throughout. Start with
[`src/iss_tracker.c`](src/iss_tracker.c); its sections follow this list.

1. **Layout**: one build for every screen. It reads `cp_screen_width()` and `cp_page_height()`
   and chooses a wide, square or small layout. The map's cell size is always a whole number of
   pixels (4 on 800 × 480, 3 on 480 × 480, 2 on 320 × 240), so the pixel art stays sharp.
2. **Custom drawing**: the map is an LVGL canvas over a pixel buffer the plugin owns. Each map
   cell is filled from a 1-degree land mask ([`src/world_map.h`](src/world_map.h), made from
   Natural Earth's public-domain coastlines by [`tools/make_map.py`](tools/make_map.py)), with lit
   northern and shaded southern coasts, a dotted 30° grid, and night and twilight worked out from
   the Sun's position. Every colour is mixed from the look's own colours.
3. **Sprites**: the station, the home cross, the trail and the radar ping are plain LVGL boxes,
   one per run of pixel-art pixels, so moving one is a single `lv_obj_set_pos`.
4. **Networking**: `cp_http_get` with a callback, one request at a time, only while the app is on
   screen; the replies are checked before they're used, and a failure keeps the last position.
5. **Animation**: one LVGL timer at a 140 ms beat. Between fetches the station keeps moving by
   dead reckoning, and when a new position disagrees with the guess, the difference fades out over
   two seconds instead of jumping.
6. **Settings**: the display's place and clock come from `cp_location` and `cp_clock_24h`; the
   plugin's own come from `plugin.json` and are read with `cp_store_get` (the display keeps them
   as text). `theme()` reads them again when either changes.
7. **Storage**: `cp_store_set` for the last position and the orbital elements, rarely, because
   every write wears the flash a little.
8. **Orbit maths**: [`src/orbit.c`](src/orbit.c) reads the TLE and moves it forward with Kepler's
   equation plus Earth's bulge (J2) and drag. It agrees with the API's full SGP4 model to about
   10 km over three days ([`tests/host_test.c`](tests/host_test.c) checks it on a PC). From it
   come the trail, the track ahead, the next pass (a day ahead in 30-second steps, refined to the
   second) and whether the pass will be visible (dark sky, sunlit station).

## Building

With the ClawPal plugin SDK (`plugins/sdk` in ClawPal's repository, or the SDK zip):

```
python <sdk>/plugin.py build plugins/iss_tracker
python <sdk>/plugin.py run plugins/iss_tracker      # install on your paired display and open it
```

The checks: `python tools/catalog.py host-tests iss_tracker` runs the orbit tests, and
`python tools/simulate.py plugins/iss_tracker --clawpal <ClawPal checkout>` renders it on every
screen size and look into `screenshots/`. [`simulator/scene.c`](simulator/scene.c) feeds the
simulator a made-up but consistent orbit, so the screenshots show a pass over Sydney, and then
takes the Wi-Fi away and makes the service fail (the `offline` and `failed` frames).

## Licence

MIT ([LICENSE](LICENSE)). The map data is Natural Earth's, in the public domain. Position data
is from [Where the ISS at?](https://wheretheiss.at/).
