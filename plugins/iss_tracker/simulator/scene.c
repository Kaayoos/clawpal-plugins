/* The ISS Tracker in the ClawPal simulator: tools/simulate.py copies this plugin into a checkout
 * of ClawPal as plugins/examples/iss_tracker and this file as tests/simulator/scenes/
 * p_iss_tracker.c, and runs `clawpal_sim.exe <dir> <look> - app p_iss_tracker` on each screen
 * size and look. It saves three frames: the app with its next pass over Warsaw, the overhead
 * alert, and the state with no answer from the service.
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
#include "buddy_plugin_backend.h"
#include "buddy_plugin_host.h"
#include "buddy_app.h"
#include "../../../plugins/examples/iss_tracker/src/orbit.h"

#define LINE1 "1 25544U 98067A   26285.25000000  .00004847  00000+0  93977-4 0  9991"
#define LINE2 "2 25544  51.6313   1.0000 0007434  75.4530 290.5000 15.49647047597288"

static iss_orbit_t orbit;
static char reply[512];

/* What api.wheretheiss.at would answer now (time() is the simulator's clock). */
static void serve_position(void)
{
    time_t now = time(NULL);
    iss_point_t p = iss_orbit_at(&orbit, (int64_t)now);
    snprintf(reply, sizeof(reply),
             "{\"name\":\"iss\",\"id\":25544,\"latitude\":%.6f,\"longitude\":%.6f,\"altitude\":%.3f,\"velocity\":27583.12,"
             "\"visibility\":\"eclipsed\",\"timestamp\":%lld,\"units\":\"kilometers\"}",
             p.lat, p.lon, p.altitude_km, (long long)now);
    sim_plugin_http_reply(reply);
}

/* Lets `seconds` pass, with a fresh position ready for every request. */
static void run(int seconds)
{
    for (int i = 0; i < seconds * 4; ++i) {
        serve_position();
        sim_live(250);
    }
}

static void set_place(const char *name, const char *lat, const char *lon)
{
    bp_store_set(0, "place", name, strlen(name));
    bp_store_set(0, "latitude", lat, strlen(lat));
    bp_store_set(0, "longitude", lon, strlen(lon));
    buddy_plugin_app(0)->theme();
}

int sim_scene_p_iss_tracker(void)
{
    if (!iss_orbit_parse(LINE1, LINE2, &orbit)) return 1;
    if (!sim_plugin_install(0, "iss_tracker", false)) return 2;
    /* The first request is for the orbital elements. */
    sim_plugin_http_reply("{\"id\":\"25544\",\"name\":\"iss\",\"line1\":\"" LINE1 "\",\"line2\":\"" LINE2 "\"}");
    if (!sim_open("p_iss_tracker")) return 3;
    if (!sim_shows("Trust 'ISS Tracker'?")) return 4;
    sim_tap_overlay("Trust");
    sim_live(100);
    /* Then positions every 5 s; the sprite glides between them. */
    run(12);
    const bool small = sim_width() == 320;
    if (!small && (!sim_shows("Next pass over Warsaw") || !sim_shows("Latitude"))) return 5;
    sim_save("p_iss_tracker");

    /* Move "home" to Sydney, under the ISS right now: the alert. */
    set_place("Sydney", "-33.87", "151.21");
    run(3);
    if (!small && !sim_shows("The ISS is over Sydney now!")) return 6;
    sim_save("p_iss_tracker-overhead");

    /* Back to Warsaw, and the service stops answering: the last position stays, in grey. */
    set_place("Warsaw", "52.23", "21.01");
    sim_plugin_http_reply("<html>502 Bad Gateway</html>");
    sim_live(16000);
    sim_save("p_iss_tracker-offline");
    return 0;
}
