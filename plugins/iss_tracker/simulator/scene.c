/* The ISS Tracker in the ClawPal simulator: tools/simulate.py builds ClawPal's simulator with
 * this plugin (tests/simulator/build.py --plugin plugins/iss_tracker), which compiles this file as
 * the scene p_iss_tracker, and runs `clawpal_sim.exe <dir> <look> - app p_iss_tracker` on each
 * screen size and look. It saves four frames: the app with its next pass over the display's
 * place (Warsaw), the overhead alert, the state without Wi-Fi, and the state when the service
 * stops answering.
 *
 * The data is made up but consistent: the real ISS's orbital elements with the epoch moved to
 * the simulator's fixed clock (12 October 2026, 10:24 UTC) and the node and anomaly turned so
 * that the ISS flies right over Sydney 90 seconds later. Every position the scene "serves" is
 * worked out from those elements with the plugin's own orbit model at the simulated time. */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "sim_scene.h"
#include "sim_plugins.h"
#include "clawpal_plugin.h"
#include "buddy_plugin_host.h"
#include "buddy_app.h"
#include "orbit.h"

#define API "https://api.wheretheiss.at/v1/satellites/25544"
#define LINE1 "1 25544U 98067A   26285.25000000  .00004847  00000+0  93977-4 0  9991"
#define LINE2 "2 25544  51.6313   1.0000 0007434  75.4530 290.5000 15.49647047597288"

static iss_orbit_t orbit;
static char position[512];
static const char tle[] = "{\"id\":\"25544\",\"name\":\"iss\",\"line1\":\"" LINE1 "\",\"line2\":\"" LINE2 "\"}";

/* What api.wheretheiss.at would answer now (time() is the simulator's clock). */
static void serve_position(void)
{
    time_t now = time(NULL);
    iss_point_t p = iss_orbit_at(&orbit, (int64_t)now);
    snprintf(position, sizeof(position),
             "{\"name\":\"iss\",\"id\":25544,\"latitude\":%.6f,\"longitude\":%.6f,\"altitude\":%.3f,\"velocity\":27583.12,"
             "\"visibility\":\"eclipsed\",\"timestamp\":%lld,\"units\":\"kilometers\"}",
             p.lat, p.lon, p.altitude_km, (long long)now);
}

/* Lets `seconds` pass, with a fresh position ready for every request. */
static void run(int seconds)
{
    for (int i = 0; i < seconds * 4; ++i) {
        serve_position();
        sim_live(250);
    }
}

/* The display's own place (Clock & weather), which the plugin reads with cp_location. */
static void move_home(const char *name, double lat, double lon)
{
    sim_set_location(name, lat, lon);
    buddy_plugin_app(0)->theme();
}

int sim_scene_p_iss_tracker(void)
{
    if (!iss_orbit_parse(LINE1, LINE2, &orbit)) return 1;
    if (!sim_plugin_install(0, "iss_tracker", false)) return 2;
    /* Each URL its own reply: the orbital elements, and positions (kept fresh by run()). */
    serve_position();
    sim_plugin_http_route(API "/tles", 200, tle);
    sim_plugin_http_route(API, 200, position);
    if (!sim_open("p_iss_tracker")) return 3;
    if (!sim_shows("Trust 'ISS Tracker'?")) return 4;
    sim_tap_overlay("Trust");
    sim_live(100);
    /* Positions every 5 s; the sprite glides between them. */
    run(12);
    const bool small = sim_width() == 320;
    if (!small && (!sim_shows("Next pass over Warsaw") || !sim_shows("Latitude"))) return 5;
    sim_save("p_iss_tracker");

    /* Move the display's place to Sydney, under the ISS right now: the alert. */
    move_home("Sydney", -33.87, 151.21);
    run(3);
    if (!small && !sim_shows("The ISS is over Sydney now!")) return 6;
    sim_save("p_iss_tracker-overhead");

    /* Back to Warsaw, and the Wi-Fi goes: the last position stays, in grey. */
    move_home("Warsaw", 52.2297, 21.0122);
    sim_plugin_wifi(false);
    sim_live(16000);
    if (!small && !sim_shows_part("No Wi-Fi")) return 7;
    sim_save("p_iss_tracker-offline");

    /* Wi-Fi is back, but the service answers with an error. */
    sim_plugin_wifi(true);
    sim_plugin_http_route(API, 502, "<html>502 Bad Gateway</html>");
    sim_live(16000);
    if (!small && !sim_shows_part("Service not answering")) return 8;
    sim_save("p_iss_tracker-failed");
    return 0;
}
