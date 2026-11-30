/* ISS Tracker: the International Space Station on a pixel-art world map, live.
 *
 * This file is meant to be read. It is a complete ClawPal plugin that shows, one part at a
 * time, the things most plugins need:
 *
 *   1. Layout       - one build for every screen: read the size, choose a layout.
 *   2. Drawing      - a pixel-art map painted into our own pixel buffer (an LVGL canvas).
 *   3. Sprites      - small pictures made of plain boxes that move over the map.
 *   4. Networking   - cp_http_get every few seconds, parsing the reply, coping with failure.
 *   5. Animation    - one LVGL timer, a fixed step, smooth motion between network updates.
 *   6. Settings     - the display's own place and clock (cp_location, cp_clock_24h), and values
 *                     the user sets for this plugin on the PC, read with cp_store_get.
 *   7. Storage      - remembering things across restarts (and not wearing out the flash).
 *   8. The hooks    - create, show, theme, second, status, wants_screen, destroy.
 *
 * Where the numbers come from: api.wheretheiss.at, a free service that needs no key. One call
 * gives the ISS's position, height and speed; another gives its orbital elements (a "TLE"),
 * from which orbit.c predicts where it will be: the path ahead on the map and the next time it
 * passes over the user's place.
 *
 * The page fills the screen above the display's footer. Colours always come from cp_color(), so
 * the map follows the look the user picked (Crab, Studio, Crab v2 and Crastudio). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "clawpal_plugin.h"
#include "orbit.h"
#include "world_map.h"

/* ---- Tunables ---------------------------------------------------------------------------- */

#define API "https://api.wheretheiss.at/v1/satellites/25544"   /* 25544: the ISS's catalogue number */
#define FETCH_EVERY_MS 5000          /* a new position this often while the app is on screen */
#define RETRY_MS 15000               /* after a failure, wait a little longer */
#define TLE_EVERY_S (12 * 3600)      /* fresh orbital elements twice a day */
#define TLE_RETRY_MS (5 * 60000)
#define STEP_MS 140                  /* the animation beat: about 7 steps a second, like old games */
#define CORRECT_MS 2000              /* how long a correction from a new position takes to fade */
#define EXTRAPOLATE_S 20             /* keep moving this long after the last position, then stop */
#define STALE_S 30                   /* a position older than this isn't "live" any more */
#define SAVE_EVERY_S 600             /* write the last position to flash at most this often */
#define TRAIL_S 600                  /* the trail shows the last ten minutes */
#define AHEAD_S 2700                 /* the dotted track shows the next 45 minutes */
#define TRAIL_CELLS 48
#define AHEAD_DOTS 40
#define MIN_ELEVATION 10.0f          /* a "pass": the ISS at least this many degrees above the horizon */

/* ---- State ------------------------------------------------------------------------------- */

/* One position report. */
typedef struct {
    int64_t when;                    /* Unix seconds, from the API */
    float lat, lon, altitude, speed; /* degrees, kilometres, km/h */
} fix_t;

enum { NET_WAITING, NET_LIVE, NET_OFFLINE, NET_FAILED };
enum { REQUEST_POSITION = 1, REQUEST_TLE = 2 };
enum { LAYOUT_WIDE, LAYOUT_SQUARE, LAYOUT_SMALL };
enum { STAT_LAT, STAT_LON, STAT_ALT, STAT_SPEED, STATS };

/* What's kept in storage under "tle": the two lines and when we fetched them. */
typedef struct {
    int64_t fetched;
    char line1[70], line2[70];
} saved_tle_t;

static struct {
    /* -- widgets -- */
    lv_obj_t *page;
    int layout;
    lv_obj_t *map_box;               /* holds the map and everything drawn over it; clips them */
    lv_obj_t *map;                   /* the canvas showing `pixels` */
    lv_color_t *pixels;              /* map_w x map_h colours, ours to draw into */
    uint8_t *land;                   /* cols x rows: 1 where the map cell is land */
    int cell, cols, rows, map_w, map_h;
    lv_obj_t *trail[TRAIL_CELLS], *ahead[AHEAD_DOTS];
    lv_obj_t *station, *ping, *home;
    lv_obj_t *panels[8], *truss[8], *light;   /* the station sprite's boxes, by colour */
    int panel_count, truss_count, station_w, station_h;
    lv_obj_t *home_boxes[4];
    int home_count;
    lv_obj_t *caption[STATS], *value[STATS], *status;
    int status_bottom;
    lv_obj_t *card, *card_caption, *card_title, *card_detail;
    lv_timer_t *timer;
    /* -- what we know -- */
    fix_t fix, previous;
    bool have_fix, have_previous;
    uint32_t fix_ms;                 /* cp_millis() when `fix` arrived */
    float shown_lat, shown_lon;      /* where the sprite is drawn now */
    bool have_shown;
    float correct_lat, correct_lon;  /* the jump a new fix would cause, faded out over CORRECT_MS */
    iss_orbit_t orbit;
    bool have_orbit;
    int64_t tle_fetched, saved_at;
    iss_pass_t pass;
    bool have_pass, no_pass;
    int64_t pass_retry;
    /* -- settings -- */
    char place[64];  /* the display's place name (up to 63 bytes) or the setting */
    float home_lat, home_lon;
    bool have_home, imperial, open_on_pass;
    /* -- the network -- */
    int net;
    bool busy;
    uint32_t next_fetch_ms, next_tle_ms;
    /* -- the screen -- */
    bool shown, overhead, want_screen;
    uint32_t step, map_minute;
} iss;

/* ---- Small helpers ----------------------------------------------------------------------- */

static lv_color_t ink(cp_color_role_t role) { return lv_color_hex(cp_color(role)); }

/* `amount`/255 of role a, the rest of role b: how every map colour is made from the look's own
 * colours, so a new look recolours the map for free. */
static lv_color_t blend(cp_color_role_t a, cp_color_role_t b, uint8_t amount)
{
    return lv_color_mix(ink(a), ink(b), amount);
}

static float wrap_lon(float lon)
{
    while (lon >= 180.0f) lon -= 360.0f;
    while (lon < -180.0f) lon += 360.0f;
    return lon;
}

/* A number with a fixed number of decimals, using whole-number arithmetic only (printf's %f
 * isn't guaranteed in every C library build). Polish writes a decimal comma. */
static void fixed(char *out, size_t size, float value, int decimals)
{
    int scale = decimals == 2 ? 100 : decimals == 1 ? 10 : 1;
    long n = (long)(value * scale + (value < 0 ? -0.5f : 0.5f));
    const char *sign = n < 0 ? "-" : "";
    if (n < 0) n = -n;
    char point = strcmp(cp_language(), "pl") ? '.' : ',';
    if (decimals) snprintf(out, size, "%s%ld%c%0*ld", sign, n / scale, point, decimals, n % scale);
    else snprintf(out, size, "%s%ld", sign, n);
}

/* 27581 -> "27,581" (English) or "27 581" (Polish). */
static void thousands(char *out, size_t size, long n)
{
    if (n < 1000) { snprintf(out, size, "%ld", n); return; }
    snprintf(out, size, "%ld%c%03ld", n / 1000, strcmp(cp_language(), "pl") ? ',' : ' ', n % 1000);
}

/* A time of day in the display's time zone, as the user set the display's clock: "21:14", or
 * "9:14 PM" with 12-hour times. */
static void clock_text(char *out, size_t size, int64_t when)
{
    time_t t = (time_t)when;
    struct tm local;
    localtime_r(&t, &local);
    strftime(out, size, cp_clock_24h() ? "%H:%M" : "%I:%M %p", &local);
    if (out[0] == '0' && !cp_clock_24h()) memmove(out, out + 1, strlen(out));
}

/* One of the eight compass points, from the comma-separated "dirs" string. */
static void compass(char *out, size_t size, float azimuth)
{
    int index = (int)((azimuth + 22.5f) / 45.0f) % 8;
    const char *p = cp_str("dirs");
    for (int i = 0; i < index && p; ++i) { p = strchr(p, ','); if (p) ++p; }
    if (!p) { out[0] = 0; return; }
    size_t n = 0;
    while (p[n] && p[n] != ',' && n + 1 < size) { out[n] = p[n]; ++n; }
    out[n] = 0;
}

/* A setting as text (the display keeps every setting as text in the plugin's storage). */
static bool setting(const char *key, char *out, size_t size)
{
    int n = cp_store_get(key, out, size - 1);
    if (n < 0 || n >= (int)size) { out[0] = 0; return false; }
    out[n] = 0;
    return true;
}

/* ---- 6. Settings ------------------------------------------------------------------------- */

/* Reads "52.23" or "52,23" or "-0.12"; false for anything else or out of range. */
static bool parse_degrees(const char *text, float limit, float *out)
{
    char copy[24];
    snprintf(copy, sizeof(copy), "%s", text);
    for (char *p = copy; *p; ++p) if (*p == ',') *p = '.';
    char *end;
    double value = strtod(copy, &end);
    while (*end == ' ') ++end;
    if (end == copy || *end || value < -limit || value > limit) return false;
    *out = (float)value;
    return true;
}

/* Where "home" is: the place the display already knows from its Clock & weather settings
 * (cp_location), the same one its Weather app uses. The plugin's own place settings from
 * plugin.json are the fallback, for a display without a place. The user changes either on the
 * PC, and the display calls theme(), which calls this again. Every read has a fallback, because
 * a display with older firmware may not know settings at all. */
static void read_settings(void)
{
    char text[40];
    float lat = 0, lon = 0;
    bool had = iss.have_home;
    float old_lat = iss.home_lat, old_lon = iss.home_lon;
    cp_location_t here;
    if (cp_location(&here) && here.latitude >= -90 && here.latitude <= 90 && here.longitude >= -180 && here.longitude <= 180) {
        lat = (float)here.latitude;
        lon = (float)here.longitude;
        iss.have_home = true;
        snprintf(iss.place, sizeof(iss.place), "%s", here.name);
    } else {
        iss.have_home = setting("latitude", text, sizeof(text)) && parse_degrees(text, 90, &lat) &&
                        setting("longitude", text, sizeof(text)) && parse_degrees(text, 180, &lon);
        if (!setting("latitude", text, sizeof(text)) && !setting("longitude", text, sizeof(text))) {
            lat = 52.23f; lon = 21.01f; iss.have_home = true;   /* no settings at all: Warsaw */
        }
        if (!setting("place", iss.place, sizeof(iss.place)) || !iss.place[0]) { iss.place[0] = '?'; iss.place[1] = 0; }
    }
    iss.home_lat = lat;
    iss.home_lon = lon;
    iss.imperial = setting("units", text, sizeof(text)) && !strcmp(text, "imperial");
    iss.open_on_pass = setting("open_on_pass", text, sizeof(text)) && !strcmp(text, "1");
    /* A new place needs a new pass. */
    if (had != iss.have_home || old_lat != iss.home_lat || old_lon != iss.home_lon) {
        iss.have_pass = iss.no_pass = false;
        iss.pass_retry = 0;
    }
}

/* ---- 7. Storage -------------------------------------------------------------------------- */

/* Storage is the display's flash (NVS). Each write wears it a little, so the last position is
 * saved every ten minutes and when the app hides, never on every update. Values are raw bytes;
 * reading checks the length, so a value from an older version of the plugin is simply ignored. */
static void save_fix(void)
{
    if (!iss.have_fix || iss.fix.when == iss.saved_at) return;
    if (cp_store_set("last", &iss.fix, sizeof(iss.fix))) iss.saved_at = iss.fix.when;
}

static void load_saved(void)
{
    fix_t fix;
    if (cp_store_get("last", &fix, sizeof(fix)) == (int)sizeof(fix) && fix.lat >= -90 && fix.lat <= 90) {
        iss.fix = fix;
        iss.have_fix = true;
        iss.saved_at = fix.when;
        iss.fix_ms = cp_millis();
        iss.shown_lat = fix.lat;
        iss.shown_lon = fix.lon;
        iss.have_shown = true;
    }
    saved_tle_t tle;
    if (cp_store_get("tle", &tle, sizeof(tle)) == (int)sizeof(tle)) {
        tle.line1[69] = tle.line2[69] = 0;
        if (iss_orbit_parse(tle.line1, tle.line2, &iss.orbit)) {
            iss.have_orbit = true;
            iss.tle_fetched = tle.fetched;
        }
    }
}

/* ---- 2. Drawing the map ------------------------------------------------------------------ */

/* How much of a one-degree square is land, 0 to 3, from the generated mask (world_map.h). */
static int land_level(float lat, float lon)
{
    int row = (int)(90.0f - lat), col = (int)(lon + 180.0f);
    if (row < 0) row = 0;
    if (row >= WORLD_MAP_ROWS) row = WORLD_MAP_ROWS - 1;
    if (col < 0) col = 0;
    if (col >= WORLD_MAP_COLS) col = WORLD_MAP_COLS - 1;
    int index = row * WORLD_MAP_COLS + col;
    return (world_map[index >> 2] >> ((index & 3) * 2)) & 3;
}

/* The centre of a map cell, in degrees. The map is "equirectangular": longitude runs evenly
 * across, latitude evenly down, which is the simplest projection and the one the ISS's
 * wavy ground track is usually drawn on. */
static float cell_lat(float row) { return 90.0f - (row + 0.5f) * 180.0f / (float)iss.rows; }
static float cell_lon(float col) { return -180.0f + (col + 0.5f) * 360.0f / (float)iss.cols; }

/* Decides once, for this screen's cell size, which cells are land: each samples nine points of
 * the mask and is land when enough of them are. Bigger cells then still keep small islands. */
static void make_land(void)
{
    for (int r = 0; r < iss.rows; ++r)
        for (int c = 0; c < iss.cols; ++c) {
            int sum = 0;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    sum += land_level(cell_lat((float)r - 0.5f + (float)(2 * i + 1) / 6.0f),
                                      cell_lon((float)c - 0.5f + (float)(2 * j + 1) / 6.0f));
            iss.land[r * iss.cols + c] = sum >= 11;
        }
}

static bool is_land(int r, int c)
{
    if (r < 0 || r >= iss.rows) return false;
    c = (c + iss.cols) % iss.cols;    /* the map wraps round left to right */
    return iss.land[r * iss.cols + c];
}

/* Fills one map cell (cell x cell screen pixels) in the pixel buffer. */
static void fill_cell(int r, int c, lv_color_t colour)
{
    for (int y = 0; y < iss.cell; ++y) {
        lv_color_t *row = iss.pixels + (size_t)(r * iss.cell + y) * (size_t)iss.map_w + (size_t)(c * iss.cell);
        for (int x = 0; x < iss.cell; ++x) row[x] = colour;
    }
}

/* Paints the whole map: sea, land with a lit northern coast and a shaded southern one (light
 * comes from the top, as in most pixel art), a dotted 30-degree grid on the sea, and the
 * night side of the Earth in darker tones. Called at start, when the look changes and once a
 * minute as the night moves west. Then lv_obj_invalidate() tells LVGL to show the new pixels. */
static void draw_map(void)
{
    if (!iss.pixels) return;
    /* The palette, from the look's colours. */
    const lv_color_t sea = blend(CP_COLOR_SURFACE, CP_COLOR_RULE, 215);
    const lv_color_t grid = blend(CP_COLOR_RULE, CP_COLOR_SURFACE, 170);
    const lv_color_t land = blend(CP_COLOR_MUTED, CP_COLOR_RULE, 120);
    const lv_color_t lit = blend(CP_COLOR_TEXT, CP_COLOR_MUTED, 70);
    const lv_color_t shade = blend(CP_COLOR_MUTED, CP_COLOR_RULE, 60);
    const lv_color_t night_sea = blend(CP_COLOR_BG, CP_COLOR_SURFACE, 150);
    const lv_color_t night_grid = blend(CP_COLOR_RULE, CP_COLOR_BG, 110);
    const lv_color_t night_land = lv_color_mix(land, ink(CP_COLOR_BG), 110);
    const lv_color_t night_lit = lv_color_mix(lit, ink(CP_COLOR_BG), 90);
    const lv_color_t night_shade = lv_color_mix(shade, ink(CP_COLOR_BG), 110);

    /* Where the Sun is overhead. A cell is in night when the Sun is more than 6 degrees below
     * its horizon, and in twilight (drawn as a checkerboard of day and night) between 0 and
     * 6 degrees. sin(elevation) = sin(lat) sin(sun_lat) + cos(lat) cos(sun_lat) cos(lon - sun_lon). */
    const int64_t now = cp_wall_clock();
    float sun_lat = 0, sun_lon = 0;
    if (now) iss_sun_at(now, &sun_lat, &sun_lon);
    const float rad = 3.14159265f / 180.0f;
    const float ss = sinf(sun_lat * rad), cs = cosf(sun_lat * rad);
    for (int r = 0; r < iss.rows; ++r) {
        const float lat = cell_lat((float)r);
        const float sl = sinf(lat * rad), cl = cosf(lat * rad);
        /* Which rows hold a grid line (every 30 degrees of latitude)? */
        const bool lat_line = (int)((90.0f - (float)r * 180.0f / (float)iss.rows) / 30.0f) !=
                              (int)((90.0f - (float)(r + 1) * 180.0f / (float)iss.rows - 0.001f) / 30.0f);
        for (int c = 0; c < iss.cols; ++c) {
            const float lon = cell_lon((float)c);
            const float sun = now ? sl * ss + cl * cs * cosf((lon - sun_lon) * rad) : 1.0f;
            const bool night = sun < -0.105f || (sun < 0.0f && (r + c) % 2);
            const bool lon_line = (int)(((float)c * 360.0f / (float)iss.cols) / 30.0f) !=
                                  (int)(((float)(c + 1) * 360.0f / (float)iss.cols - 0.001f) / 30.0f);
            lv_color_t colour;
            if (is_land(r, c)) {
                if (!is_land(r - 1, c)) colour = night ? night_lit : lit;            /* sea above: lit edge */
                else if (!is_land(r + 1, c)) colour = night ? night_shade : shade;   /* sea below: shadow */
                else colour = night ? night_land : land;
            } else if ((lat_line && c % 2 == 0) || (lon_line && r % 2 == 0)) {
                colour = night ? night_grid : grid;                                 /* dotted grid */
            } else {
                colour = night ? night_sea : sea;
            }
            fill_cell(r, c, colour);
        }
    }
    lv_obj_invalidate(iss.map);
}

/* ---- 3. Sprites made of boxes ------------------------------------------------------------ */

/* A sprite is drawn as rows of letters, one per pixel-art pixel. Each run of the same letter
 * becomes one plain LVGL box, cell x cell screen pixels per letter, so the picture stays crisp
 * at any size and moving it is just lv_obj_set_pos on its parent. */
static const char *const STATION[] = {
    /* The ISS from above: solar arrays (P) at both ends of the long truss (T), the modules
     * across the middle (M) and a light (L) that blinks while the data is live. */
    "PP.....PP",
    "PP..M..PP",
    "TTTTLTTTT",
    "PP..M..PP",
    "PP.....PP",
};
static const char *const HOME[] = {".H.", "HHH", ".H."};

static void sprite_boxes(lv_obj_t *parent, const char *const *rows, int count, char letter, int scale, lv_obj_t **out, int *n, int most)
{
    for (int r = 0; r < count; ++r) {
        const char *row = rows[r];
        for (int c = 0; row[c];) {
            if (row[c] != letter) { ++c; continue; }
            int start = c;
            while (row[c] == letter) ++c;
            if (*n < most) {
                lv_obj_t *box = cp_box(parent, start * scale, r * scale, (c - start) * scale, scale);
                lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
                out[(*n)++] = box;
            }
        }
    }
}

/* Builds the station, its ping square, the home marker, the trail and the track ahead. */
static void make_sprites(void)
{
    const int s = iss.cell < 2 ? 2 : iss.cell;
    /* The track ahead and the trail first, so the station sits on top of them. */
    for (int i = 0; i < AHEAD_DOTS; ++i) {
        iss.ahead[i] = cp_box(iss.map_box, 0, 0, iss.cell, iss.cell);
        lv_obj_set_style_bg_opa(iss.ahead[i], LV_OPA_COVER, 0);
        cp_visible(iss.ahead[i], false);
    }
    for (int i = 0; i < TRAIL_CELLS; ++i) {
        iss.trail[i] = cp_box(iss.map_box, 0, 0, iss.cell, iss.cell);
        cp_visible(iss.trail[i], false);
    }
    iss.home = cp_box(iss.map_box, 0, 0, 3 * iss.cell, 3 * iss.cell);
    sprite_boxes(iss.home, HOME, 3, 'H', iss.cell, iss.home_boxes, &iss.home_count, 4);
    cp_visible(iss.home, false);
    /* The ping: a square outline that grows out of the station and fades, like a radar blip. */
    iss.ping = cp_box(iss.map_box, 0, 0, 10, 10);
    lv_obj_set_style_border_width(iss.ping, s / 2 > 0 ? s / 2 : 1, 0);
    cp_visible(iss.ping, false);
    iss.station_w = 9 * s;
    iss.station_h = 5 * s;
    iss.station = cp_box(iss.map_box, 0, 0, iss.station_w, iss.station_h);
    sprite_boxes(iss.station, STATION, 5, 'P', s, iss.panels, &iss.panel_count, 8);
    sprite_boxes(iss.station, STATION, 5, 'T', s, iss.truss, &iss.truss_count, 8);
    sprite_boxes(iss.station, STATION, 5, 'M', s, iss.truss, &iss.truss_count, 8);
    int one = 0;
    sprite_boxes(iss.station, STATION, 5, 'L', s, &iss.light, &one, 1);
    cp_visible(iss.station, false);
}

/* ---- 1. Layout --------------------------------------------------------------------------- */

static lv_obj_t *label(lv_obj_t *parent, int x, int y, int w, int font, cp_color_role_t role)
{
    return cp_text(parent, "", x, y, w, cp_font(font), cp_color(role));
}

/* Chooses the cell size and the map's size for the space it has: the biggest whole-number cell
 * that still gives at least 136 columns (under three degrees a cell), and a 2:1 map. Whole
 * numbers only: a cell of 2.5 pixels would blur. */
static void fit_map(int width, int height)
{
    int cell = 6;
    while (cell > 2 && width / cell < 136) --cell;
    int cols = width / cell, rows = cols / 2;
    if (rows * cell > height) { rows = height / cell; cols = rows * 2; }
    iss.cell = cell;
    iss.cols = cols;
    iss.rows = rows;
    iss.map_w = cols * cell;
    iss.map_h = rows * cell;
}

static void make_map(lv_obj_t *page, int x, int y)
{
    iss.map_box = cp_box(page, x, y, iss.map_w, iss.map_h);
    iss.pixels = malloc((size_t)iss.map_w * (size_t)iss.map_h * sizeof(lv_color_t));
    iss.land = malloc((size_t)iss.cols * (size_t)iss.rows);
    if (!iss.pixels || !iss.land) {
        /* PSRAM is plentiful on every ClawPal, but a plugin should never crash on NULL. */
        free(iss.pixels); free(iss.land);
        iss.pixels = NULL; iss.land = NULL;
        cp_text(iss.map_box, "Not enough memory for the map", 8, 8, iss.map_w - 16, cp_font(14), cp_color(CP_COLOR_WARNING));
        return;
    }
    /* A canvas is an image whose pixels live in our buffer: we write colours into `pixels`
     * directly (it is plain memory) and call lv_obj_invalidate when we've changed them. */
    iss.map = lv_canvas_create(iss.map_box);
    lv_canvas_set_buffer(iss.map, iss.pixels, iss.map_w, iss.map_h, LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(iss.map, 0, 0);
    make_land();
    make_sprites();
}

/* Wide screens (800 x 480): the map with the four numbers beside it and the next pass below.
 * Square ones (480 x 480): the map on top, the numbers in a 2 x 2 grid, the pass below.
 * Small ones (320 x 240): the map, then two lines of small text. */
static void make_layout(lv_obj_t *page)
{
    const int w = cp_screen_width(), h = cp_page_height();
    if (h < 300) iss.layout = LAYOUT_SMALL;
    else if (w >= 640 && w * 10 > h * 14) iss.layout = LAYOUT_WIDE;
    else iss.layout = LAYOUT_SQUARE;

    if (iss.layout == LAYOUT_WIDE) {
        const int m = 16, gap = 16, info_w = w / 4 < 180 ? 180 : w / 4 > 260 ? 260 : w / 4, card_h = 104;
        fit_map(w - 2 * m - gap - info_w, h - 2 * m - gap - card_h);
        make_map(page, m, m);
        const int x = m + iss.map_w + gap, stat_h = (iss.map_h - 40) / STATS;   /* room for a two-line status */
        for (int i = 0; i < STATS; ++i) {
            iss.caption[i] = label(page, x, m + i * stat_h, w - m - x, 16, CP_COLOR_MUTED);
            iss.value[i] = label(page, x, m + i * stat_h + 20, w - m - x, 24, CP_COLOR_TEXT);
        }
        /* Up to two lines, kept level with the map's bottom edge (show_text). */
        iss.status = label(page, x, m + iss.map_h - 18, w - m - x, 14, CP_COLOR_MUTED);
        lv_label_set_long_mode(iss.status, LV_LABEL_LONG_WRAP);
        iss.status_bottom = m + iss.map_h;
        const int card_y = m + iss.map_h + gap, card_hh = h - m - card_y;
        iss.card = cp_card(page, 14);
        lv_obj_set_pos(iss.card, m, card_y);
        lv_obj_set_size(iss.card, w - 2 * m, card_hh);
        iss.card_caption = label(iss.card, 18, 12, w - 2 * m - 36, 16, CP_COLOR_MUTED);
        iss.card_title = label(iss.card, 18, 34, w - 2 * m - 36, 32, CP_COLOR_TEXT);
        iss.card_detail = label(iss.card, 18, card_hh - 30, w - 2 * m - 36, 16, CP_COLOR_MUTED);
    } else if (iss.layout == LAYOUT_SQUARE) {
        const int m = 16;
        fit_map(w - 2 * m, h * 52 / 100);
        const int x = (w - iss.map_w) / 2, y = 12;
        make_map(page, x, y);
        iss.status = label(page, x, y + iss.map_h + 4, iss.map_w, 14, CP_COLOR_MUTED);
        lv_obj_set_style_text_align(iss.status, LV_TEXT_ALIGN_RIGHT, 0);
        const int top = y + iss.map_h + 24, col_w = (iss.map_w - 16) / 2, row_h = 50;
        for (int i = 0; i < STATS; ++i) {
            const int sx = x + (i % 2) * (col_w + 16), sy = top + (i / 2) * row_h;
            iss.caption[i] = label(page, sx, sy, col_w, 14, CP_COLOR_MUTED);
            iss.value[i] = label(page, sx, sy + 17, col_w, 24, CP_COLOR_TEXT);
        }
        const int card_y = top + 2 * row_h + 6;
        iss.card = cp_card(page, 14);
        lv_obj_set_pos(iss.card, x, card_y);
        lv_obj_set_size(iss.card, iss.map_w, h - 12 - card_y);
        iss.card_caption = label(iss.card, 14, 7, iss.map_w - 28, 14, CP_COLOR_MUTED);
        iss.card_title = label(iss.card, 14, 26, iss.map_w - 28, 20, CP_COLOR_TEXT);
    } else {
        /* Two 14-pixel lines under the map; the map takes what's left. */
        const int m = 8, line = 18;
        fit_map(w - 2 * m, h - 6 - 4 - 2 * line - 4);
        const int x = (w - iss.map_w) / 2, y = 6;
        make_map(page, x, y);
        const int ty = y + iss.map_h + 5, third = (w - 2 * m) / 3;
        iss.value[STAT_LAT] = label(page, m, ty, third + 30, 14, CP_COLOR_TEXT);
        iss.value[STAT_ALT] = label(page, m + third + 40, ty, third - 40, 14, CP_COLOR_TEXT);
        iss.value[STAT_SPEED] = label(page, m + 2 * third, ty, third, 14, CP_COLOR_TEXT);
        lv_obj_set_style_text_align(iss.value[STAT_SPEED], LV_TEXT_ALIGN_RIGHT, 0);
        iss.card_title = label(page, m, ty + line, w - 2 * m, 14, CP_COLOR_MUTED);
    }
    for (int i = 0; i < STATS; ++i) if (iss.value[i]) cp_theme_numerals(iss.value[i]);
    if (iss.card_title && iss.layout != LAYOUT_SMALL) cp_theme_numerals(iss.card_title);
}

/* ---- Where to draw the station ----------------------------------------------------------- */

/* Screen pixel of a latitude and longitude on the map. */
static int map_x(float lon) { return (int)((lon + 180.0f) / 360.0f * (float)iss.map_w + 0.5f); }
static int map_y(float lat) { return (int)((90.0f - lat) / 180.0f * (float)iss.map_h + 0.5f); }

/* The difference of two longitudes, the short way round: crossing the date line from 179 E to
 * 179 W is 2 degrees, not 358. */
static float lon_delta(float to, float from) { return wrap_lon(to - from); }

/* ---- 5. Animation: where the ISS is right now -------------------------------------------- */

/* Between network updates the ISS keeps moving: we continue from the last position along the
 * direction and speed of the last two ("dead reckoning"). When a new position arrives it rarely
 * matches the guess exactly; instead of jumping, the difference is remembered and faded out over
 * two seconds, so the sprite glides onto the new track. All of this is a function of the clock,
 * not of how often we're called, so it's smooth however busy the display is. */
static void predict(uint32_t ms, float *lat, float *lon)
{
    float age = (float)(uint32_t)(ms - iss.fix_ms) / 1000.0f;
    if (age > EXTRAPOLATE_S) age = EXTRAPOLATE_S;
    *lat = iss.fix.lat;
    *lon = iss.fix.lon;
    if (iss.have_previous && iss.net == NET_LIVE) {
        float dt = (float)(iss.fix.when - iss.previous.when);
        if (dt > 0 && dt < 60) {
            *lat += (iss.fix.lat - iss.previous.lat) / dt * age;
            *lon += lon_delta(iss.fix.lon, iss.previous.lon) / dt * age;
        }
    }
    float fade = 1.0f - (float)(uint32_t)(ms - iss.fix_ms) / (float)CORRECT_MS;
    if (fade > 0) { *lat += iss.correct_lat * fade; *lon += iss.correct_lon * fade; }
    if (*lat > 90) *lat = 90;
    if (*lat < -90) *lat = -90;
    *lon = wrap_lon(*lon);
}

/* The orbit model's idea of where the ISS was, nudged to agree with the latest real position
 * (the model is a few kilometres off; the nudge keeps the trail joined to the sprite). */
static void modelled(int64_t when, float *lat, float *lon)
{
    iss_point_t p = iss_orbit_at(&iss.orbit, when);
    *lat = p.lat;
    *lon = p.lon;
    if (iss.have_fix) {
        iss_point_t at_fix = iss_orbit_at(&iss.orbit, iss.fix.when);
        *lat += iss.fix.lat - at_fix.lat;
        *lon = wrap_lon(*lon + lon_delta(iss.fix.lon, at_fix.lon));
    }
}

static int cell_col(float lon) { int c = (int)((lon + 180.0f) / 360.0f * (float)iss.cols); return c < 0 ? 0 : c >= iss.cols ? iss.cols - 1 : c; }
static int cell_row(float lat) { int r = (int)((90.0f - lat) / 180.0f * (float)iss.rows); return r < 0 ? 0 : r >= iss.rows ? iss.rows - 1 : r; }

/* The fading trail behind the ISS and the dotted track ahead, one map cell per box. They need
 * the orbit model, so they appear once the TLE has arrived (or was in storage). */
static void place_tracks(void)
{
    if (!iss.map) return;
    int used = 0, dots = 0;
    if (iss.have_orbit && iss.have_fix) {
        /* "Now" for the tracks is the time the sprite shows, so they meet it even when the
         * position is old (offline). */
        int64_t now = iss.fix.when + (int64_t)((uint32_t)(cp_millis() - iss.fix_ms) / 1000);
        if (iss.net != NET_LIVE) now = iss.fix.when;
        int last_r = -1, last_c = -1;
        /* Behind: newest first, every 5 s, a box for each new cell it enters. */
        for (int64_t t = now - 5; t >= now - TRAIL_S && used < TRAIL_CELLS; t -= 5) {
            float lat, lon;
            modelled(t, &lat, &lon);
            int r = cell_row(lat), c = cell_col(lon);
            if (r == last_r && c == last_c) continue;
            last_r = r; last_c = c;
            lv_obj_t *box = iss.trail[used++];
            lv_obj_set_pos(box, c * iss.cell, r * iss.cell);
            /* Fades from 80% beside the ISS to 10% at the end. */
            int opa = 205 - (int)((now - t) * 180 / TRAIL_S);
            lv_obj_set_style_bg_opa(box, (lv_opa_t)(opa < 25 ? 25 : opa), 0);
            cp_visible(box, true);
        }
        /* Ahead: every third new cell, as dots. */
        last_r = last_c = -1;
        int count = 0;
        for (int64_t t = now + 30; t <= now + AHEAD_S && dots < AHEAD_DOTS; t += 5) {
            float lat, lon;
            modelled(t, &lat, &lon);
            int r = cell_row(lat), c = cell_col(lon);
            if (r == last_r && c == last_c) continue;
            last_r = r; last_c = c;
            if (count++ % 3) continue;
            lv_obj_set_pos(iss.ahead[dots], c * iss.cell, r * iss.cell);
            cp_visible(iss.ahead[dots++], true);
        }
    }
    for (int i = used; i < TRAIL_CELLS; ++i) cp_visible(iss.trail[i], false);
    for (int i = dots; i < AHEAD_DOTS; ++i) cp_visible(iss.ahead[i], false);
}

/* Colours of the sprites: accent while live (the one thing on screen that changes), greys
 * while offline, as if the station were asleep. */
static void paint_sprites(void)
{
    if (!iss.map) return;
    const bool live = iss.net == NET_LIVE;
    const lv_color_t panel = live ? ink(CP_COLOR_ACCENT) : ink(CP_COLOR_MUTED);
    const lv_color_t body = live ? ink(CP_COLOR_TEXT) : blend(CP_COLOR_MUTED, CP_COLOR_RULE, 140);
    for (int i = 0; i < iss.panel_count; ++i) lv_obj_set_style_bg_color(iss.panels[i], panel, 0);
    for (int i = 0; i < iss.truss_count; ++i) lv_obj_set_style_bg_color(iss.truss[i], body, 0);
    if (iss.light) lv_obj_set_style_bg_color(iss.light, body, 0);
    for (int i = 0; i < TRAIL_CELLS; ++i) lv_obj_set_style_bg_color(iss.trail[i], panel, 0);
    for (int i = 0; i < AHEAD_DOTS; ++i) {
        lv_obj_set_style_bg_color(iss.ahead[i], ink(CP_COLOR_MUTED), 0);
        lv_obj_set_style_bg_opa(iss.ahead[i], LV_OPA_70, 0);
    }
    lv_obj_set_style_border_color(iss.ping, ink(CP_COLOR_ACCENT), 0);
    for (int i = 0; i < iss.home_count; ++i) lv_obj_set_style_bg_color(iss.home_boxes[i], ink(CP_COLOR_TEXT), 0);
}

/* Puts the station where predict() says, the home cross on the user's place, and runs the two
 * little animations: the blinking light and the ping. Called every STEP_MS. */
static void place_sprites(void)
{
    if (!iss.map) return;
    const uint32_t step = iss.step;
    if (iss.have_fix) {
        predict(cp_millis(), &iss.shown_lat, &iss.shown_lon);
        iss.have_shown = true;
        const int cx = map_x(iss.shown_lon), cy = map_y(iss.shown_lat);
        lv_obj_set_pos(iss.station, cx - iss.station_w / 2, cy - iss.station_h / 2);
        cp_visible(iss.station, true);
        const bool live = iss.net == NET_LIVE;
        /* The light: on for 4 steps, off for 4. */
        if (iss.light)
            lv_obj_set_style_bg_color(iss.light, live && (step / 4) % 2 ? ink(CP_COLOR_ACCENT) : ink(live ? CP_COLOR_TEXT : CP_COLOR_RULE), 0);
        /* The ping: every 21 steps (3 s), a square grows round the station for 5 steps. */
        const int phase = (int)(step % 21);
        if (live && phase < 5) {
            const int grow = (phase + 1) * 2 * (iss.cell < 2 ? 2 : iss.cell);
            lv_obj_set_pos(iss.ping, cx - iss.station_w / 2 - grow, cy - iss.station_h / 2 - grow);
            lv_obj_set_size(iss.ping, iss.station_w + 2 * grow, iss.station_h + 2 * grow);
            lv_obj_set_style_border_opa(iss.ping, (lv_opa_t)(200 - phase * 40), 0);
            cp_visible(iss.ping, true);
        } else {
            cp_visible(iss.ping, false);
        }
    }
    if (iss.have_home) {
        lv_obj_set_pos(iss.home, cell_col(iss.home_lon) * iss.cell - iss.cell, cell_row(iss.home_lat) * iss.cell - iss.cell);
        /* Overhead: the home cross blinks in the accent colour. */
        const lv_color_t c = iss.overhead && (step / 3) % 2 ? ink(CP_COLOR_ACCENT) : ink(CP_COLOR_TEXT);
        for (int i = 0; i < iss.home_count; ++i) lv_obj_set_style_bg_color(iss.home_boxes[i], c, 0);
        cp_visible(iss.home, true);
    } else {
        cp_visible(iss.home, false);
    }
}

/* The animation timer. LVGL timers run on the UI thread, so it's safe to touch widgets here.
 * It only runs while the page is on screen (show() pauses it), which costs nothing when hidden.
 * The display stops a plugin's timers itself when it unloads the plugin. */
static void tick(lv_timer_t *timer)
{
    (void)timer;
    iss.step = cp_millis() / STEP_MS;
    place_sprites();
}

/* ---- The words ------------------------------------------------------------------------- */

static void show_numbers(void)
{
    char text[64], number[24], number2[24];
    if (!iss.have_fix) {
        for (int i = 0; i < STATS; ++i) if (iss.value[i]) cp_set_text(iss.value[i], "-");
        return;
    }
    const float lat = iss.have_shown ? iss.shown_lat : iss.fix.lat, lon = iss.have_shown ? iss.shown_lon : iss.fix.lon;
    fixed(number, sizeof(number), lat < 0 ? -lat : lat, 2);
    fixed(number2, sizeof(number2), lon < 0 ? -lon : lon, 2);
    if (iss.layout == LAYOUT_SMALL) {
        /* One label for both on small screens, with a single decimal. */
        fixed(number, sizeof(number), lat < 0 ? -lat : lat, 1);
        fixed(number2, sizeof(number2), lon < 0 ? -lon : lon, 1);
        snprintf(text, sizeof(text), "%s°%c %s°%c", number, lat < 0 ? 'S' : 'N', number2, lon < 0 ? 'W' : 'E');
        cp_set_text(iss.value[STAT_LAT], text);
    } else {
        snprintf(text, sizeof(text), "%s° %c", number, lat < 0 ? 'S' : 'N');
        cp_set_text(iss.value[STAT_LAT], text);
        snprintf(text, sizeof(text), "%s° %c", number2, lon < 0 ? 'W' : 'E');
        cp_set_text(iss.value[STAT_LON], text);
    }
    const float scale = iss.imperial ? 0.621371f : 1.0f;
    thousands(number, sizeof(number), (long)(iss.fix.altitude * scale + 0.5f));
    snprintf(text, sizeof(text), "%s %s", number, iss.imperial ? "mi" : "km");
    cp_set_text(iss.value[STAT_ALT], text);
    thousands(number, sizeof(number), (long)(iss.fix.speed * scale + 0.5f));
    snprintf(text, sizeof(text), "%s %s", number, iss.imperial ? "mph" : "km/h");
    cp_set_text(iss.value[STAT_SPEED], text);
}

/* The status line: live, offline or failing, and how old the position is. */
static void status_text(char *text, size_t size)
{
    char seen[16] = "--:--";
    if (iss.have_fix) clock_text(seen, sizeof(seen), iss.fix.when);
    if (iss.net == NET_OFFLINE) snprintf(text, size, cp_str("offline"), seen);
    else if (iss.net == NET_FAILED) snprintf(text, size, cp_str("failed"), seen);
    else if (iss.net == NET_LIVE) snprintf(text, size, cp_str("live"), (int)((uint32_t)(cp_millis() - iss.fix_ms) / 1000));
    else snprintf(text, size, "%s", cp_str("finding"));
}

/* The next-pass card (or line), and the overhead alert. */
static void show_pass(void)
{
    char caption[80] = "", title[128] = "", detail[120] = "", when[16], a[16], b[16];
    const int64_t now = cp_wall_clock();
    bool alert = false;
    if (!iss.have_home) {
        snprintf(title, sizeof(title), "%s", cp_str("no_place"));
    } else if (!now) {
        snprintf(title, sizeof(title), "%s", cp_str("no_clock"));
    } else if (iss.overhead && iss.have_orbit) {
        /* The alert: where to look, from the model, right now. */
        alert = true;
        iss_point_t p = iss_orbit_at(&iss.orbit, now);
        iss_sky_t sky = iss_sky_from(&p, now, iss.home_lat, iss.home_lon);
        compass(a, sizeof(a), sky.azimuth);
        snprintf(caption, sizeof(caption), cp_str("overhead"), iss.place);
        snprintf(title, sizeof(title), cp_str("look"), a, (int)(sky.elevation + 0.5f));
        clock_text(when, sizeof(when), iss.pass.set);
        snprintf(detail, sizeof(detail), cp_str("until"), when);
    } else if (iss.have_pass) {
        clock_text(when, sizeof(when), iss.pass.rise);
        /* Today or tomorrow, by the display's calendar (the date, not tm_yday, which not every
         * C library fills in). */
        time_t t0 = (time_t)now, t1 = (time_t)iss.pass.rise;
        struct tm today, then;
        localtime_r(&t0, &today);
        localtime_r(&t1, &then);
        snprintf(caption, sizeof(caption), cp_str("next_over"), iss.place);
        char day[48];
        snprintf(day, sizeof(day), cp_str(then.tm_mday == today.tm_mday && then.tm_mon == today.tm_mon ? "today" : "tomorrow"), when);
        const int high = (int)(iss.pass.peak_elevation + 0.5f), minutes = (int)((iss.pass.set - iss.pass.rise + 30) / 60);
        compass(a, sizeof(a), iss.pass.rise_azimuth);
        compass(b, sizeof(b), iss.pass.set_azimuth);
        snprintf(detail, sizeof(detail), cp_str(iss.pass.visible ? "pass_visible" : "pass_detail"), high, minutes > 0 ? minutes : 1, a, b);
        /* Wide screens have a detail line; elsewhere the title says it in short: "Today 17:06 · 24° · 6 min". */
        if (iss.layout == LAYOUT_WIDE) snprintf(title, sizeof(title), "%s", day);
        else snprintf(title, sizeof(title), "%s · %d° · %d min", day, high, minutes > 0 ? minutes : 1);
    } else if (iss.no_pass) {
        snprintf(caption, sizeof(caption), cp_str("next_over"), iss.place);
        snprintf(title, sizeof(title), "%s", cp_str("no_pass"));
    } else {
        snprintf(caption, sizeof(caption), cp_str("next_over"), iss.place);
        snprintf(title, sizeof(title), "%s", cp_str("computing"));
    }

    if (iss.layout == LAYOUT_SMALL) {
        /* One line: the alert, a problem with the data, or the next pass. */
        char line[200];
        if (alert) snprintf(line, sizeof(line), "ISS · %s", title);   /* "ISS · Look SW, 38° up" */
        else if (iss.net == NET_OFFLINE || iss.net == NET_FAILED) status_text(line, sizeof(line));
        else snprintf(line, sizeof(line), "%s", title);
        cp_set_text(iss.card_title, line);
        lv_obj_set_style_text_color(iss.card_title, ink(alert ? CP_COLOR_ACCENT : iss.net >= NET_OFFLINE ? CP_COLOR_WARNING : CP_COLOR_MUTED), 0);
        return;
    }
    cp_set_text(iss.card_caption, caption);
    cp_set_text(iss.card_title, title);
    if (iss.card_detail) cp_set_text(iss.card_detail, detail);
    /* The alert turns the card into the accent colour: hard to miss from across the room.
     * Otherwise it's the look's own card: filled, or only an outline in Studio. */
    const bool outlined = cp_look() == CP_LOOK_STUDIO && !alert;
    lv_obj_set_style_bg_color(iss.card, ink(alert ? CP_COLOR_ACCENT : CP_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(iss.card, outlined ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(iss.card, outlined ? 1 : 0, 0);
    lv_obj_set_style_border_color(iss.card, ink(CP_COLOR_RULE), 0);
    const lv_color_t on_card = ink(alert ? CP_COLOR_BG : CP_COLOR_TEXT), quiet = ink(alert ? CP_COLOR_BG : CP_COLOR_MUTED);
    lv_obj_set_style_text_color(iss.card_title, on_card, 0);
    lv_obj_set_style_text_color(iss.card_caption, quiet, 0);
    if (iss.card_detail) lv_obj_set_style_text_color(iss.card_detail, quiet, 0);
}

static void show_text(void)
{
    if (!iss.page) return;
    show_numbers();
    if (iss.status) {
        char text[80];
        status_text(text, sizeof(text));
        cp_set_text(iss.status, text);
        if (iss.status_bottom) {
            /* A wrapping label grows downwards; move it up by its height so it ends at the
             * bottom of the map, whether it has one line or two. */
            lv_obj_update_layout(iss.status);
            lv_obj_set_y(iss.status, (lv_coord_t)(iss.status_bottom - lv_obj_get_height(iss.status)));
        }
        lv_obj_set_style_text_color(iss.status, ink(iss.net >= NET_OFFLINE ? CP_COLOR_WARNING : CP_COLOR_MUTED), 0);
    }
    show_pass();
}

/* Everything that depends on the look: called at the start and from theme(). */
static void paint(void)
{
    static const char *const captions[STATS] = {"lat", "lon", "alt", "speed"};
    for (int i = 0; i < STATS; ++i) {
        if (iss.caption[i]) {
            cp_set_text(iss.caption[i], cp_str(captions[i]));
            lv_obj_set_style_text_color(iss.caption[i], ink(CP_COLOR_MUTED), 0);
        }
        if (iss.value[i]) lv_obj_set_style_text_color(iss.value[i], ink(CP_COLOR_TEXT), 0);
    }
    if (iss.card) lv_obj_set_style_radius(iss.card, cp_round(14), 0);
    draw_map();
    paint_sprites();
    place_tracks();
    place_sprites();
    show_text();
}

/* ---- 4. Networking ----------------------------------------------------------------------- */

/* The replies are small, flat JSON objects, e.g.
 *   {"name":"iss","id":25544,"latitude":7.12,"longitude":-97.17,"altitude":416.0,
 *    "velocity":27591.6,"visibility":"daylight","timestamp":1795966918,...}
 * so a tiny "find the key, read what follows" is enough, and it works in the ClawPal simulator
 * too. For nested JSON, the plugin API also offers cJSON (cJSON_ParseWithLength and friends). */
static const char *json_value(const char *body, const char *key)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *at = strstr(body, pattern);
    if (!at) return NULL;
    at += strlen(pattern);
    while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n') ++at;
    return *at == ':' ? at + 1 : NULL;
}

static bool json_number(const char *body, const char *key, double *out)
{
    const char *at = json_value(body, key);
    if (!at) return false;
    char *end;
    *out = strtod(at, &end);
    return end != at;
}

static bool json_text(const char *body, const char *key, char *out, size_t size)
{
    const char *at = json_value(body, key);
    if (!at) return false;
    while (*at == ' ') ++at;
    if (*at++ != '"') return false;
    size_t n = 0;
    while (at[n] && at[n] != '"' && at[n] != '\\' && n + 1 < size) { out[n] = at[n]; ++n; }
    out[n] = 0;
    return at[n] == '"';
}

/* A position report, checked: anything out of range is treated as a failed request. */
static bool parse_position(const char *body, fix_t *fix)
{
    double lat, lon, alt, speed, when;
    if (!json_number(body, "latitude", &lat) || !json_number(body, "longitude", &lon) || !json_number(body, "altitude", &alt) ||
        !json_number(body, "velocity", &speed) || !json_number(body, "timestamp", &when))
        return false;
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180 || alt < 100 || alt > 2000 || speed < 10000 || speed > 40000 || when < 1.6e9)
        return false;
    fix->lat = (float)lat;
    fix->lon = (float)lon;
    fix->altitude = (float)alt;
    fix->speed = (float)speed;
    fix->when = (int64_t)when;
    return true;
}

static void got_fix(const fix_t *fix)
{
    const uint32_t now = cp_millis();
    /* How far the sprite would jump: remember it, so predict() can fade it out. */
    if (iss.have_shown && iss.net == NET_LIVE) {
        float was_lat, was_lon;
        predict(now, &was_lat, &was_lon);
        iss.correct_lat = was_lat - fix->lat;
        iss.correct_lon = lon_delta(was_lon, fix->lon);
        /* A big jump (a long time offline) isn't worth gliding. */
        if (iss.correct_lat * iss.correct_lat + iss.correct_lon * iss.correct_lon > 25.0f) iss.correct_lat = iss.correct_lon = 0;
    } else {
        iss.correct_lat = iss.correct_lon = 0;
    }
    iss.have_previous = iss.have_fix && fix->when > iss.fix.when && fix->when - iss.fix.when < 60;
    if (iss.have_previous) iss.previous = iss.fix;
    iss.fix = *fix;
    iss.fix_ms = now;
    iss.have_fix = true;
    if (fix->when - iss.saved_at >= SAVE_EVERY_S) save_fix();
}

/* cp_http_get calls this on the UI thread when the request ends, successful or not. `user` is
 * whatever we passed in: here, which request it was. */
static void fetched(int status, const char *body, size_t length, void *user)
{
    (void)length;
    const int kind = (int)(intptr_t)user;
    const int was = iss.net;
    iss.busy = false;
    if (kind == REQUEST_TLE) {
        saved_tle_t tle;
        memset(&tle, 0, sizeof(tle));
        if (status == 200 && json_text(body, "line1", tle.line1, sizeof(tle.line1)) &&
            json_text(body, "line2", tle.line2, sizeof(tle.line2)) && iss_orbit_parse(tle.line1, tle.line2, &iss.orbit)) {
            iss.have_orbit = true;
            iss.have_pass = iss.no_pass = false;
            iss.pass_retry = 0;
            iss.tle_fetched = tle.fetched = cp_wall_clock();
            cp_store_set("tle", &tle, sizeof(tle));    /* twice a day at most: fine for flash */
            cp_log("orbit elements from %.*s", 14, tle.line1 + 18);
        } else {
            iss.next_tle_ms = cp_millis() + TLE_RETRY_MS;
            cp_log("no orbit elements (%d)", status);
        }
        iss.next_fetch_ms = cp_millis();             /* the position next, straight away */
    } else {
        fix_t fix;
        if (status == 200 && parse_position(body, &fix)) {
            got_fix(&fix);
            iss.net = NET_LIVE;
            iss.next_fetch_ms = cp_millis() + FETCH_EVERY_MS;
        } else {
            /* Keep the last position; say why there's no new one. */
            iss.net = status == CP_HTTP_OFFLINE || !cp_wifi_connected() ? NET_OFFLINE : NET_FAILED;
            iss.next_fetch_ms = cp_millis() + RETRY_MS;
            cp_log("position failed (%d)", status);
        }
    }
    if (was != iss.net) paint_sprites();
    place_tracks();
    show_text();
}

/* Starts the next request when one is due. One at a time (the display allows one per plugin),
 * and only while the page is on screen: nobody needs a position no one sees. */
static void maybe_fetch(void)
{
    const uint32_t now = cp_millis();
    if (iss.busy || !iss.shown || (int32_t)(now - iss.next_fetch_ms) < 0) return;
    const int64_t wall = cp_wall_clock();
    const bool tle_due = (!iss.have_orbit || (wall && wall - iss.tle_fetched > TLE_EVERY_S)) && (int32_t)(now - iss.next_tle_ms) >= 0;
    const int kind = tle_due ? REQUEST_TLE : REQUEST_POSITION;
    /* 1 KB is plenty: the replies are about 300 bytes. A bigger reply ends as CP_HTTP_TOO_LARGE. */
    int started = cp_http_get(kind == REQUEST_TLE ? API "/tles" : API, 1024, fetched, (void *)(intptr_t)kind);
    if (started == 0) { iss.busy = true; return; }
    /* Not started (no Wi-Fi, say): the callback won't come, so handle it here. */
    if (started != CP_HTTP_BUSY) fetched(started, "", 0, (void *)(intptr_t)kind);
}

/* ---- The next pass ----------------------------------------------------------------------- */

static void update_pass(void)
{
    const int64_t now = cp_wall_clock();
    if (!now || !iss.have_orbit || !iss.have_home) { iss.overhead = false; return; }
    if (iss.have_pass && now > iss.pass.set) iss.have_pass = false;
    if (!iss.have_pass && now >= iss.pass_retry) {
        /* A day ahead in 30-second steps: a fraction of a second, once per pass. */
        iss.have_pass = iss_next_pass(&iss.orbit, iss.home_lat, iss.home_lon, MIN_ELEVATION, now, 86400, &iss.pass);
        iss.no_pass = !iss.have_pass;
        iss.pass_retry = now + (iss.have_pass ? 0 : 3600);
    }
    const bool was = iss.overhead;
    iss.overhead = iss.have_pass && now >= iss.pass.rise && now <= iss.pass.set;
    /* The moment it rises, ask to be opened (if the user wants that). */
    if (iss.overhead && !was && iss.open_on_pass && !iss.shown) iss.want_screen = true;
}

/* ---- 8. The hooks ------------------------------------------------------------------------ */

static void create(lv_obj_t *page)
{
    memset(&iss, 0, sizeof(iss));
    iss.page = page;
    iss.shown = true;
    read_settings();
    load_saved();
    make_layout(page);
    update_pass();
    paint();
    /* The animation, every STEP_MS. Timers belong to the plugin: the display deletes them when
     * it unloads it, so destroy() needn't. */
    iss.timer = lv_timer_create(tick, STEP_MS, NULL);
    maybe_fetch();
}

static void show(bool shown)
{
    iss.shown = shown;
    if (!iss.timer) return;
    if (shown) {
        lv_timer_resume(iss.timer);
        iss.next_fetch_ms = cp_millis();      /* a fresh position as soon as it's back */
        maybe_fetch();
    } else {
        lv_timer_pause(iss.timer);
        save_fix();
    }
}

/* The look or the language changed, or a setting on the PC. */
static void theme(void)
{
    read_settings();
    update_pass();
    paint();
}

/* Once a second, on screen or not. */
static void second(void)
{
    update_pass();
    if (!iss.shown) return;
    /* A position older than STALE_S isn't live, even if no request has failed yet. */
    if (iss.net == NET_LIVE && (uint32_t)(cp_millis() - iss.fix_ms) > STALE_S * 1000u) {
        iss.net = cp_wifi_connected() ? NET_FAILED : NET_OFFLINE;
        paint_sprites();
    }
    maybe_fetch();
    /* The night side moves a quarter of a degree a minute: redraw the map once a minute. */
    const uint32_t minute = cp_millis() / 60000;
    if (minute != iss.map_minute) { iss.map_minute = minute; draw_map(); }
    if (cp_millis() / 1000 % 5 == 0) place_tracks();
    show_text();
}

/* The line on the app's tile and on Home. */
static const char *status(char *buffer, size_t size, bool home)
{
    (void)home;
    char when[16];
    if (iss.overhead) snprintf(buffer, size, "%s", cp_str("status_over"));
    else if (iss.have_pass) { clock_text(when, sizeof(when), iss.pass.rise); snprintf(buffer, size, cp_str("status_next"), when); }
    else return NULL;   /* the description from plugin.json */
    return buffer;
}

/* For "autoload" plugins: true asks the display to open the app now. */
static bool wants_screen(void)
{
    bool wants = iss.want_screen;
    iss.want_screen = false;
    return wants;
}

/* Before the display unloads the plugin. It deletes the page and our timers itself; the memory
 * we took with malloc is ours to give back. */
static void destroy(void)
{
    save_fix();
    free(iss.pixels);
    free(iss.land);
    iss.pixels = NULL;
    iss.land = NULL;
    iss.page = NULL;
    iss.map = NULL;
    iss.timer = NULL;
}

static cp_app_t app = {
    .create = create, .show = show, .theme = theme, .second = second, .status = status,
    .wants_screen = wants_screen, .destroy = destroy,
};
CLAWPAL_PLUGIN(app)
