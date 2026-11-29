/* Checks the orbit model on a PC against positions from api.wheretheiss.at, which runs the
 * full SGP4 model on the same TLE. The catalog's CI compiles and runs every plugin's
 * tests/host_test.c (tools/catalog.py host-tests); locally:
 *
 *     zig cc -O2 -I src tests/host_test.c src/orbit.c -o host_test.exe && host_test.exe
 *     gcc -O2 -I src tests/host_test.c src/orbit.c -lm -o host_test && ./host_test
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "orbit.h"

/* Fetched 2026-11-29 from /v1/satellites/25544/tles and /positions. */
static const char *LINE1 = "1 25544U 98067A   26332.87866778  .00004847  00000+0  93977-4 0  9994";
static const char *LINE2 = "2 25544  51.6313 205.0615 0007434  75.4530 284.7282 15.49647047597283";
static const struct { long long when; double lat, lon, alt; } api[] = {
    {1795966918, 7.1240871454771, -97.165985208141, 416.03198757825},
    {1795967518, 35.722463458363, -70.869060336492, 415.92787223902},
    {1795970518, -43.922682177497, 111.24881498863, 437.18763887748},
    {1795988518, -27.096690490272, 141.94723290406, 427.69171934732},
    {1796010118, -50.614332040462, 0.68655359321359, 439.77521168802},
    {1796053318, -9.334775532468, 78.682489972165, 421.82983216925},
    {1796096518, 49.975472526252, 178.65048002127, 418.5583276673},
    {1796139718, 11.014896678291, -105.87866656221, 416.05204892382},
};

static int failures;
static void check(int ok, const char *what)
{
    if (!ok) { ++failures; printf("FAIL %s\n", what); }
}

/* Distance along the ground between two points, km. */
static double ground_km(double lat1, double lon1, double lat2, double lon2)
{
    const double r = M_PI / 180;
    double c = sin(lat1 * r) * sin(lat2 * r) + cos(lat1 * r) * cos(lat2 * r) * cos((lon1 - lon2) * r);
    return 6371.0 * acos(c > 1 ? 1 : c < -1 ? -1 : c);
}

int main(void)
{
    iss_orbit_t orbit;
    check(iss_orbit_parse(LINE1, LINE2, &orbit), "the TLE parses");
    /* A changed digit breaks the checksum; a short line is refused. */
    char broken[70];
    memcpy(broken, LINE2, 70);
    broken[20] = broken[20] == '1' ? '2' : '1';
    iss_orbit_t unused;
    check(!iss_orbit_parse(LINE1, broken, &unused), "a bad checksum is refused");
    check(!iss_orbit_parse(LINE1, "2 25544", &unused), "a short line is refused");
    check(!iss_orbit_parse(LINE2, LINE1, &unused), "swapped lines are refused");

    /* Positions: within 40 km for the first day and 100 km after it (the model is about 10 km off). A map cell is
     * 200 to 400 km wide. */
    for (size_t i = 0; i < sizeof(api) / sizeof(api[0]); ++i) {
        iss_point_t p = iss_orbit_at(&orbit, api[i].when);
        double hours = (api[i].when - api[0].when) / 3600.0 + (api[0].when - orbit.epoch) / 3600.0;
        double off = ground_km(p.lat, p.lon, api[i].lat, api[i].lon);
        double limit = hours < 24 ? 40 : 100;
        printf("%5.1f h after the epoch: model %7.2f %8.2f %5.0f km, API %7.2f %8.2f %5.0f km, %5.1f km apart\n", hours,
               p.lat, p.lon, p.altitude_km, api[i].lat, api[i].lon, api[i].alt, off);
        char what[64];
        snprintf(what, sizeof(what), "position %zu within %.0f km", i, limit);
        check(off < limit, what);
        check(fabs(p.altitude_km - api[i].alt) < 15, "altitude within 15 km");
    }

    /* The Sun: on 2026-11-29 at 15:41:58 UTC (the first fixture time) the API puts it over
     * 21.55 S, 58.41 W (its solar_lon 301.59 is degrees east). */
    float slat, slon;
    iss_sun_at(api[0].when, &slat, &slon);
    printf("sun over %.2f %.2f\n", slat, slon);
    check(fabs(slat - -21.548) < 0.1 && fabs(slon - (301.591 - 360)) < 0.3, "the Sun's position");

    /* Passes over Warsaw: each one must really be above 10 degrees between rise and set, and
     * below it just outside them; and the next one starts after the last one ended. */
    const float lat = 52.23f, lon = 21.01f;
    long long from = api[0].when;
    int passes = 0;
    for (int n = 0; n < 6; ++n) {
        iss_pass_t pass;
        if (!iss_next_pass(&orbit, lat, lon, 10.0f, from, 86400, &pass)) break;
        ++passes;
        iss_point_t before = iss_orbit_at(&orbit, pass.rise - 2), after = iss_orbit_at(&orbit, pass.set + 2);
        iss_point_t top = iss_orbit_at(&orbit, pass.peak);
        float e0 = iss_sky_from(&before, pass.rise - 2, lat, lon).elevation, e1 = iss_sky_from(&after, pass.set + 2, lat, lon).elevation;
        float ep = iss_sky_from(&top, pass.peak, lat, lon).elevation;
        printf("pass %d: rise +%lld s, %lld s long, peak %.1f deg az %.0f -> %.0f, %s\n", n, pass.rise - api[0].when,
               pass.set - pass.rise, pass.peak_elevation, pass.rise_azimuth, pass.set_azimuth, pass.visible ? "visible" : "not visible");
        check(pass.rise >= from && pass.rise < pass.peak && pass.peak < pass.set, "rise < peak < set");
        check(e0 < 10.0f && e1 < 10.0f && ep >= 10.0f && fabsf(ep - pass.peak_elevation) < 0.01f, "the pass's edges");
        check(pass.set - pass.rise > 30 && pass.set - pass.rise < 900, "a pass lasts minutes");
        from = pass.set + 1;
    }
    check(passes >= 3, "Warsaw gets several passes a day");

    /* A pass in progress is reported with its rise in the past. */
    iss_pass_t first, during;
    iss_next_pass(&orbit, lat, lon, 10.0f, api[0].when, 86400, &first);
    check(iss_next_pass(&orbit, lat, lon, 10.0f, first.peak, 86400, &during) && llabs(during.rise - first.rise) <= 1,
          "a pass in progress");

    printf(failures ? "%d FAILED\n" : "all orbit checks passed\n", failures);
    return failures != 0;
}
