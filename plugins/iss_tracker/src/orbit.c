/* The ISS Tracker's orbit model (orbit.h says what it is for and how exact it is).
 *
 * A short tour, for anyone new to orbits:
 *
 * 1. A TLE describes an ellipse around the Earth at one moment (its "epoch"): how tilted it is
 *    (inclination), where it crosses the equator going north (the ascending node, measured as a
 *    right ascension against the stars), how stretched it is (eccentricity), where its lowest
 *    point is (argument of perigee), where on the ellipse the satellite was (mean anomaly) and
 *    how many times a day it goes round (mean motion).
 * 2. Kepler: the mean anomaly grows steadily with time. Solving Kepler's equation turns it into
 *    the real position on the ellipse.
 * 3. Earth isn't a perfect sphere. Its bulge (J2) makes the ascending node drift west by about
 *    five degrees a day for the ISS and turns the ellipse within its plane. Those two rates are
 *    worked out once from the elements.
 * 4. That gives a position in an "inertial" frame fixed to the stars. The Earth turns under it,
 *    so for latitude and longitude we turn the frame back by the sidereal angle (GMST).
 *
 * Units: angles in radians inside, degrees at the edges; distances in Earth radii inside and
 * kilometres outside; time in minutes since the epoch inside and Unix seconds outside. */
#include "orbit.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979f
#define TWO_PI 6.28318530717959f
#define DEG (PI / 180.0f)                  /* degrees to radians */
#define XKE 0.0743669161f                  /* sqrt(Earth's GM) in Earth radii^1.5 per minute */
#define J2 1.082616e-3f                    /* how much Earth bulges at the equator */
#define EARTH_KM 6378.135f                 /* equatorial radius */
#define E2 0.00669438f                     /* WGS-84 eccentricity squared: Earth is 21 km flatter at the poles */
#define J2000 946728000                    /* 2000-01-01 12:00 UTC, the zero of the star-time formulas */

/* ---- Reading a TLE ---- */

/* The last digit of each line is a checksum: the sum of its digits, minus signs counting 1. */
static bool checksum_ok(const char *line)
{
    int sum = 0;
    for (int i = 0; i < 68; ++i) {
        if (line[i] >= '0' && line[i] <= '9') sum += line[i] - '0';
        else if (line[i] == '-') sum += 1;
    }
    return line[68] == '0' + sum % 10;
}

/* TLEs are fixed columns, counted from 1 as in NORAD's documents. */
static double column(const char *line, int first, int last, const char *prefix)
{
    char text[24];
    size_t lead = strlen(prefix), n = (size_t)(last - first + 1);
    memcpy(text, prefix, lead);
    memcpy(text + lead, line + first - 1, n);
    text[lead + n] = 0;
    return strtod(text, NULL);
}

/* Days from 1970-01-01 to a date (Howard Hinnant's days_from_civil). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static bool line_ok(const char *line, char number)
{
    return line && strnlen(line, 69) == 69 && line[0] == number && line[1] == ' ' && checksum_ok(line);
}

bool iss_orbit_parse(const char *line1, const char *line2, iss_orbit_t *out)
{
    if (!line_ok(line1, '1') || !line_ok(line2, '2')) return false;
    iss_orbit_t o;
    memset(&o, 0, sizeof(o));
    /* Epoch: two-digit year (57-99 are 1900s) and the day of the year with a fraction. */
    int year = (int)column(line1, 19, 20, "");
    year += year < 57 ? 2000 : 1900;
    double day = column(line1, 21, 32, "");
    o.epoch = ((double)days_from_civil(year, 1, 1) + day - 1.0) * 86400.0;
    /* Drag: the TLE gives half the change of the mean motion, in revolutions per day^2. */
    o.half_ndot = (float)(column(line1, 34, 43, "") * 6.283185307179586 / (1440.0 * 1440.0));
    o.inclination = (float)column(line2, 9, 16, "") * DEG;
    o.raan = (float)column(line2, 18, 25, "") * DEG;
    o.eccentricity = (float)column(line2, 27, 33, "0.");  /* the decimal point is implied */
    o.perigee = (float)column(line2, 35, 42, "") * DEG;
    o.mean_anomaly = (float)column(line2, 44, 51, "") * DEG;
    float revs_per_day = (float)column(line2, 53, 63, "");
    if (revs_per_day < 1.0f || revs_per_day > 17.0f || o.eccentricity >= 0.9f) return false;

    /* The mean motion in a TLE is "Kozai's"; SGP4 first turns it into Brouwer's, which is what
     * Kepler's law wants. Skipping this puts the ISS a few degrees off after a day. */
    const float n0 = revs_per_day * TWO_PI / 1440.0f;            /* radians per minute */
    const float c = cosf(o.inclination), theta2 = c * c;
    const float beta2 = 1.0f - o.eccentricity * o.eccentricity, beta = sqrtf(beta2);
    const float a1 = powf(XKE / n0, 2.0f / 3.0f);
    const float shape = 0.75f * J2 * (3.0f * theta2 - 1.0f) / (beta * beta2);
    const float d1 = shape / (a1 * a1);
    const float a0 = a1 * (1.0f - d1 / 3.0f - d1 * d1 - 134.0f / 81.0f * d1 * d1 * d1);
    const float d0 = shape / (a0 * a0);
    const float n = n0 / (1.0f + d0);
    o.semi_major = a0 / (1.0f - d0);
    /* J2's slow turning: the mean anomaly runs a little fast, the node drifts west and the
     * perigee moves round. p2 is the square of the ellipse's semi-latus rectum. */
    const float p2 = o.semi_major * o.semi_major * beta2 * beta2;
    o.motion = n * (1.0f + 0.75f * J2 * (3.0f * theta2 - 1.0f) * beta / p2);
    o.perigee_rate = 0.75f * J2 * n * (5.0f * theta2 - 1.0f) / p2;
    o.raan_rate = -1.5f * J2 * n * c / p2;
    *out = o;
    return true;
}

/* ---- Star time and the Sun ---- */

/* An angle in degrees, given as a double that may be large, as a float in [0, 360). */
static float wrap_degrees(double degrees)
{
    degrees -= 360.0 * (double)(int64_t)(degrees / 360.0);
    if (degrees < 0) degrees += 360.0;
    return (float)degrees;
}

/* Greenwich mean sidereal time: how far the Earth has turned against the stars, in radians.
 * 360.9856... degrees a day is 360 per day plus 0.9856 (one extra turn a year); splitting the
 * whole days off first keeps the big number out of the float. */
static float sidereal(int64_t when)
{
    int64_t s = when - J2000, days = s / 86400, rest = s % 86400;
    if (rest < 0) { rest += 86400; --days; }
    double degrees = 280.46061837 + 360.0 * (double)rest / 86400.0 + 0.98564736629 * ((double)days + (double)rest / 86400.0);
    return wrap_degrees(degrees) * DEG;
}

/* The Sun's direction as a unit vector in the inertial frame (the Astronomical Almanac's
 * low-precision formula: good to about a hundredth of a degree). */
static void sun_vector(int64_t when, float v[3])
{
    double d = (double)(when - J2000) / 86400.0;
    float g = wrap_degrees(357.529 + 0.98560028 * d) * DEG;      /* mean anomaly */
    float q = wrap_degrees(280.459 + 0.98564736 * d);            /* mean longitude, degrees */
    float ecliptic = (q + 1.915f * sinf(g) + 0.020f * sinf(2.0f * g)) * DEG;
    float tilt = (23.439f - 0.00000036f * (float)d) * DEG;       /* Earth's axial tilt */
    v[0] = cosf(ecliptic);
    v[1] = cosf(tilt) * sinf(ecliptic);
    v[2] = sinf(tilt) * sinf(ecliptic);
}

static float wrap_longitude(float degrees)
{
    degrees = fmodf(degrees + 180.0f, 360.0f);
    if (degrees < 0) degrees += 360.0f;
    return degrees - 180.0f;
}

/* asinf isn't among the plugin API's exports; atan2f is, and gives the same angle. */
static float arcsin(float x) { return atan2f(x, sqrtf(x * x < 1.0f ? 1.0f - x * x : 0.0f)); }

void iss_sun_at(int64_t when, float *lat, float *lon)
{
    float v[3];
    sun_vector(when, v);
    *lat = arcsin(v[2]) / DEG;
    *lon = wrap_longitude((atan2f(v[1], v[0]) - sidereal(when)) / DEG);
}

float iss_sun_elevation(int64_t when, float lat, float lon)
{
    float v[3];
    sun_vector(when, v);
    float phi = lat * DEG, local = lon * DEG + sidereal(when);
    float up = cosf(phi) * cosf(local) * v[0] + cosf(phi) * sinf(local) * v[1] + sinf(phi) * v[2];
    return arcsin(up) / DEG;
}

/* ---- Where the ISS is ---- */

iss_point_t iss_orbit_at(const iss_orbit_t *o, int64_t when)
{
    const float t = (float)(((double)when - o->epoch) / 60.0);   /* minutes since the epoch */
    /* Kepler's equation, M = E - e sin E, solved for E by Newton's method: the ISS's orbit is
     * nearly round (e < 0.001), so three steps reach a float's precision. */
    float m = fmodf(o->mean_anomaly + o->motion * t + o->half_ndot * t * t, TWO_PI);
    const float e = o->eccentricity;
    float ea = m;
    for (int i = 0; i < 4; ++i) ea -= (ea - e * sinf(ea) - m) / (1.0f - e * cosf(ea));
    /* The true anomaly (the real angle from perigee) and the distance from Earth's centre. */
    const float nu = atan2f(sqrtf(1.0f - e * e) * sinf(ea), cosf(ea) - e);
    const float r = o->semi_major * (1.0f - e * cosf(ea)) * EARTH_KM;
    /* Turn the point from the orbit's plane into the inertial frame. */
    const float u = o->perigee + o->perigee_rate * t + nu;    /* angle from the ascending node */
    const float node = o->raan + o->raan_rate * t;
    const float ci = cosf(o->inclination), si = sinf(o->inclination);
    iss_point_t p;
    p.x = r * (cosf(node) * cosf(u) - sinf(node) * sinf(u) * ci);
    p.y = r * (sinf(node) * cosf(u) + cosf(node) * sinf(u) * ci);
    p.z = r * sinf(u) * si;
    /* Longitude: the inertial angle less how far the Earth has turned. Latitude: geodetic, as
     * maps use, found in a few steps because Earth is slightly flattened. */
    p.lon = wrap_longitude((atan2f(p.y, p.x) - sidereal(when)) / DEG);
    const float flat = sqrtf(p.x * p.x + p.y * p.y);
    float phi = atan2f(p.z, flat), radius = EARTH_KM;
    for (int i = 0; i < 3; ++i) {
        float s = sinf(phi);
        radius = EARTH_KM / sqrtf(1.0f - E2 * s * s);
        phi = atan2f(p.z + E2 * radius * s, flat);
    }
    p.lat = phi / DEG;
    p.altitude_km = flat / cosf(phi) - radius;
    return p;
}

bool iss_in_sunlight(const iss_point_t *p, int64_t when)
{
    /* Earth's shadow, taken as a cylinder behind it: the ISS is in it when it's on the night
     * side and closer to the Earth-Sun line than Earth's radius. */
    float v[3];
    sun_vector(when, v);
    float along = p->x * v[0] + p->y * v[1] + p->z * v[2];
    if (along > 0) return true;
    float dx = p->x - along * v[0], dy = p->y - along * v[1], dz = p->z - along * v[2];
    return dx * dx + dy * dy + dz * dz > EARTH_KM * EARTH_KM;
}

iss_sky_t iss_sky_from(const iss_point_t *p, int64_t when, float lat, float lon)
{
    /* The watcher's position in the same inertial frame: on the flattened Earth, turned by the
     * sidereal angle. */
    const float phi = lat * DEG, local = lon * DEG + sidereal(when);
    const float sp = sinf(phi), cp = cosf(phi), sl = sinf(local), cl = cosf(local);
    const float radius = EARTH_KM / sqrtf(1.0f - E2 * sp * sp);
    const float rx = p->x - radius * cp * cl, ry = p->y - radius * cp * sl, rz = p->z - radius * (1.0f - E2) * sp;
    /* The line of sight split into south, east and up ("topocentric" coordinates). */
    const float south = sp * cl * rx + sp * sl * ry - cp * rz;
    const float east = -sl * rx + cl * ry;
    const float up = cp * cl * rx + cp * sl * ry + sp * rz;
    iss_sky_t sky;
    sky.elevation = atan2f(up, sqrtf(south * south + east * east)) / DEG;
    sky.azimuth = atan2f(east, -south) / DEG;
    if (sky.azimuth < 0) sky.azimuth += 360.0f;
    return sky;
}

/* ---- Passes ---- */

typedef struct {
    const iss_orbit_t *orbit;
    float lat, lon, min_elevation;
} watch_t;

static float elevation(const watch_t *w, int64_t when)
{
    iss_point_t p = iss_orbit_at(w->orbit, when);
    return iss_sky_from(&p, when, w->lat, w->lon).elevation;
}

/* The moment between `below` and `above` (elevation under and over the limit) where it
 * crosses, to the second, by halving the gap. */
static int64_t crossing(const watch_t *w, int64_t below, int64_t above)
{
    while (below - above > 1 || above - below > 1) {
        int64_t middle = below + (above - below) / 2;
        if (elevation(w, middle) >= w->min_elevation) above = middle; else below = middle;
    }
    return above;
}

bool iss_next_pass(const iss_orbit_t *orbit, float lat, float lon, float min_elevation, int64_t from, int64_t horizon,
                   iss_pass_t *out)
{
    /* Step through time 30 s at a time looking for the ISS above the limit. A pass above 10
     * degrees lasts a few minutes, so 30 s steps find all but the barest grazes. */
    const int64_t step = 30;
    const watch_t w = {orbit, lat, lon, min_elevation};
    int64_t rise = 0;
    if (elevation(&w, from) >= min_elevation) {
        /* Already up: walk back to where this pass rose (a pass lasts at most ~12 minutes). */
        int64_t t = from;
        while (t > from - 900 && elevation(&w, t - step) >= min_elevation) t -= step;
        rise = crossing(&w, t - step, t);
    } else {
        int64_t t = from;
        for (; t <= from + horizon; t += step)
            if (elevation(&w, t + step) >= min_elevation) break;
        if (t > from + horizon) return false;
        rise = crossing(&w, t, t + step);
    }
    /* Follow it until it sets, keeping the highest sample. */
    int64_t t = rise, peak = rise;
    float best = elevation(&w, rise);
    while (t < rise + 1200) {
        float e = elevation(&w, t + step);
        if (e < min_elevation) break;
        t += step;
        if (e > best) { best = e; peak = t; }
    }
    int64_t set = crossing(&w, t + step, t);
    /* Then the top to two seconds, near the best sample. */
    for (int64_t s = peak - step; s <= peak + step; s += 2) {
        if (s < rise || s > set) continue;
        float e = elevation(&w, s);
        if (e > best) { best = e; peak = s; }
    }
    iss_point_t at_rise = iss_orbit_at(orbit, rise), at_peak = iss_orbit_at(orbit, peak), at_set = iss_orbit_at(orbit, set);
    out->rise = rise;
    out->peak = peak;
    out->set = set;
    out->peak_elevation = best;
    out->rise_azimuth = iss_sky_from(&at_rise, rise, lat, lon).azimuth;
    out->peak_azimuth = iss_sky_from(&at_peak, peak, lat, lon).azimuth;
    out->set_azimuth = iss_sky_from(&at_set, set, lat, lon).azimuth;
    /* Easy to see with the naked eye: the sky is dark (the Sun 6 degrees below the horizon or
     * more) while sunlight still reaches the ISS, at its highest or as it rises. */
    out->visible = iss_sun_elevation(peak, lat, lon) < -6.0f &&
                   (iss_in_sunlight(&at_peak, peak) || iss_in_sunlight(&at_rise, rise));
    return true;
}
