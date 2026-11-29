#pragma once
/* A small orbit model for the ISS: where it is at any moment, and when it next rises over a
 * place on the ground. Plain C with no LVGL, so tools/test_orbit.c can check it on a PC.
 *
 * It reads the two-line elements (TLE) that NORAD publishes for every satellite and moves them
 * forward in time with Kepler's laws plus the two biggest corrections for a low orbit: Earth's
 * bulge at the equator (J2), which turns the orbit's plane and spins its ellipse, and air drag,
 * which the TLE gives as a slow change of the mean motion. The full SGP4 model that NASA and
 * the API use is about ten times longer; this one stays within a few kilometres to a few tens
 * of kilometres over a day, which is plenty for a pixel map and for "the next pass at 21:14".
 *
 * Every function here is pure: the same inputs always give the same answer, so the plugin can
 * call them for any time it likes (the trail behind the ISS, the track ahead, a pass tomorrow).
 * Floats are good enough for the angles; times are whole Unix seconds in int64_t. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    double epoch;            /* when the elements were measured, Unix seconds */
    float inclination;       /* radians */
    float raan;              /* right ascension of the ascending node at the epoch, radians */
    float eccentricity;
    float perigee;           /* argument of perigee at the epoch, radians */
    float mean_anomaly;      /* at the epoch, radians */
    float half_ndot;         /* drag: half the change of mean motion, radians per minute^2 */
    /* Worked out once by iss_orbit_parse: */
    float semi_major;        /* Earth radii */
    float motion;            /* mean motion with J2, radians per minute */
    float raan_rate;         /* radians per minute */
    float perigee_rate;      /* radians per minute */
} iss_orbit_t;

/* Where something is over the Earth. */
typedef struct {
    float lat, lon;          /* degrees: north and east are positive, lon in [-180, 180) */
    float altitude_km;
    float x, y, z;           /* the position in kilometres, Earth-centred inertial (for the shadow test) */
} iss_point_t;

/* Where a satellite is in a watcher's sky. */
typedef struct {
    float elevation;         /* degrees above the horizon (negative: below it) */
    float azimuth;           /* degrees from north, clockwise */
} iss_sky_t;

/* One pass over a place: the ISS above `min_elevation` from `rise` to `set`. */
typedef struct {
    int64_t rise, peak, set;     /* Unix seconds */
    float peak_elevation;        /* degrees */
    float rise_azimuth, set_azimuth, peak_azimuth;
    bool visible;                /* the ISS is in sunlight while the sky at the place is dark */
} iss_pass_t;

/* Reads the two lines of a TLE (69 characters each; checksums checked). False when either line
 * is malformed, which also protects against a corrupted copy in storage. */
bool iss_orbit_parse(const char *line1, const char *line2, iss_orbit_t *out);

/* Where the ISS is at `when`. */
iss_point_t iss_orbit_at(const iss_orbit_t *orbit, int64_t when);

/* How high and in which direction a point appears from a place on the ground. */
iss_sky_t iss_sky_from(const iss_point_t *point, int64_t when, float lat, float lon);

/* The latitude and longitude where the Sun is straight overhead at `when`, in degrees. */
void iss_sun_at(int64_t when, float *lat, float *lon);

/* How high the Sun stands over a place, in degrees (negative at night). */
float iss_sun_elevation(int64_t when, float lat, float lon);

/* True when the ISS at `point` is in sunlight rather than in Earth's shadow. */
bool iss_in_sunlight(const iss_point_t *point, int64_t when);

/* The first pass over (lat, lon) above `min_elevation` that hasn't ended by `from`, looking up
 * to `horizon` seconds ahead. A pass in progress counts (its `rise` is then in the past).
 * False when there's none in that time. Costs about 4,000 positions for a day ahead. */
bool iss_next_pass(const iss_orbit_t *orbit, float lat, float lon, float min_elevation, int64_t from, int64_t horizon,
                   iss_pass_t *out);
