/* Native ARM64 iOS 27 Weather (org.ios27.weather).
 *
 * Fetches real-time weather & 5-day forecast via NSURLSession from Open-Meteo
 * (no API key needed) with authentic sky-blue iOS Weather cards & city switcher.
 */
#include "ios27_uikit_common.h"
#include <dispatch/dispatch.h>

typedef struct {
    const char *name;
    double lat;
    double lon;
} city_t;

static const city_t kWeatherCities[] = {
    { "New York",    40.7128, -74.0060 },
    { "Ashburn",     39.0438, -77.4874 },
    { "Los Angeles", 34.0522, -118.2437 },
    { "Chicago",     41.8781, -87.6298 },
    { "Miami",       25.7617, -80.1918 },
    { "London",      51.5074, -0.1278 },
    { "Tokyo",       35.6762, 139.6503 },
};
static const int kCityCount = (int)(sizeof(kWeatherCities) / sizeof(kWeatherCities[0]));

static int g_city_idx = 0;
static id g_city_lbl = nil;
static id g_temp_lbl = nil;
static id g_cond_lbl = nil;
static id g_detail_lbl = nil;
static id g_forecast_stack = nil;
static id g_city_btns[7] = { nil };

static const char *wmo_desc(int code) {
    if (code == 0) return "Clear Sky";
    if (code <= 2) return "Partly Cloudy";
    if (code == 3) return "Overcast";
    if (code == 45 || code == 48) return "Foggy";
    if (code >= 51 && code <= 57) return "Drizzle";
    if (code >= 61 && code <= 67) return "Rain";
    if (code >= 71 && code <= 77) return "Snow";
    if (code >= 80 && code <= 82) return "Rain Showers";
    if (code >= 95) return "Thunderstorm";
    return "Fair";
}

static double num_double(id obj) {
    if (!obj) return 0.0;
    return ((double (*)(id, SEL))objc_msgSend)(obj, sel_registerName("doubleValue"));
}
static int num_int(id obj) {
    if (!obj) return 0;
    return ((int (*)(id, SEL))objc_msgSend)(obj, sel_registerName("intValue"));
}

static void fetch_weather(int idx) {
    g_city_idx = idx;
    for (int i = 0; i < kCityCount; i++) {
        if (g_city_btns[i]) {
            vmsg1(g_city_btns[i], "setBackgroundColor:",
                  i == idx ? make_color(0.20, 0.56, 0.96, 1.0) : make_color(0.11, 0.24, 0.44, 0.85));
        }
    }
    const city_t *c = &kWeatherCities[idx];
    vmsg1(g_city_lbl, "setText:", nsstr(c->name));
    vmsg1(g_cond_lbl, "setText:", nsstr("Updating live forecast..."));

    char url_buf[512];
    snprintf(url_buf, sizeof(url_buf),
             "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
             "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min"
             "&temperature_unit=fahrenheit&wind_speed_unit=mph&timezone=auto&forecast_days=5",
             c->lat, c->lon);
    id url = msg1((id)objc_getClass("NSURL"), "URLWithString:", nsstr(url_buf));
    id session = msg0((id)objc_getClass("NSURLSession"), "sharedSession");
    id task = ((id (*)(id, SEL, id, void (^)(id, id, id)))objc_msgSend)(
        session, sel_registerName("dataTaskWithURL:completionHandler:"), url,
        ^(id data, id resp, id err) {
            (void)resp;
            id json = nil;
            if (data && !err) {
                json = ((id (*)(Class, SEL, id, unsigned long, id *))objc_msgSend)(
                    objc_getClass("NSJSONSerialization"),
                    sel_registerName("JSONObjectWithData:options:error:"), data, 0UL, NULL);
            }
            if (json) msg0(json, "retain");
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!json || g_city_idx != idx) {
                    if (!json && g_city_idx == idx) {
                        vmsg1(g_cond_lbl, "setText:", nsstr("Offline (check Wi-Fi)"));
                    }
                    if (json) vmsg0(json, "release");
                    return;
                }
                id cur = msg1(json, "objectForKey:", nsstr("current"));
                if (cur) {
                    double t = num_double(msg1(cur, "objectForKey:", nsstr("temperature_2m")));
                    double feels = num_double(msg1(cur, "objectForKey:", nsstr("apparent_temperature")));
                    int hum = num_int(msg1(cur, "objectForKey:", nsstr("relative_humidity_2m")));
                    double wind = num_double(msg1(cur, "objectForKey:", nsstr("wind_speed_10m")));
                    int code = num_int(msg1(cur, "objectForKey:", nsstr("weather_code")));
                    char tbuf[32], dbuf[128];
                    snprintf(tbuf, sizeof(tbuf), "%.0f°", t);
                    snprintf(dbuf, sizeof(dbuf), "Feels %.0f°  ·  Humidity %d%%  ·  Wind %.0f mph",
                             feels, hum, wind);
                    vmsg1(g_temp_lbl, "setText:", nsstr(tbuf));
                    vmsg1(g_cond_lbl, "setText:", nsstr(wmo_desc(code)));
                    vmsg1(g_detail_lbl, "setText:", nsstr(dbuf));
                }
                id daily = msg1(json, "objectForKey:", nsstr("daily"));
                if (daily && g_forecast_stack) {
                    clear_stack(g_forecast_stack);
                    id dates = msg1(daily, "objectForKey:", nsstr("time"));
                    id highs = msg1(daily, "objectForKey:", nsstr("temperature_2m_max"));
                    id lows  = msg1(daily, "objectForKey:", nsstr("temperature_2m_min"));
                    id codes = msg1(daily, "objectForKey:", nsstr("weather_code"));
                    unsigned long n = dates ? umsg0(dates, "count") : 0;
                    for (unsigned long i = 0; i < n && i < 5; i++) {
                        const char *ds = cstr(msg1_u(dates, "objectAtIndex:", i));
                        double hi = num_double(msg1_u(highs, "objectAtIndex:", i));
                        double lo = num_double(msg1_u(lows, "objectAtIndex:", i));
                        int cd = num_int(msg1_u(codes, "objectAtIndex:", i));
                        id card = make_view(make_color(0.08, 0.20, 0.38, 0.72), 14.0);
                        pin_const_eq(msg0(card, "heightAnchor"), 50.0);
                        id row = make_stack(0, 8.0);
                        vmsg1(card, "addSubview:", row);
                        pin_eq(msg0(row, "leadingAnchor"), msg0(card, "leadingAnchor"), 14.0);
                        pin_eq(msg0(row, "trailingAnchor"), msg0(card, "trailingAnchor"), -14.0);
                        pin_eq(msg0(row, "centerYAnchor"), msg0(card, "centerYAnchor"), 0.0);
                        char lbuf[64], rbuf[64];
                        snprintf(lbuf, sizeof(lbuf), "%s  (%s)", i == 0 ? "Today" : ds, wmo_desc(cd));
                        snprintf(rbuf, sizeof(rbuf), "L:%.0f°   H:%.0f°", lo, hi);
                        vmsg1(row, "addArrangedSubview:",
                              make_label(lbuf, 14.0, 0.35, make_color(1, 1, 1, 1), 1, 0));
                        vmsg1(row, "addArrangedSubview:",
                              make_label(rbuf, 15.0, 0.5, make_color(0.84, 0.93, 1.0, 1.0), 1, 2));
                        vmsg1(g_forecast_stack, "addArrangedSubview:", card);
                    }
                }
                vmsg0(json, "release");
            });
        });
    vmsg0(task, "resume");
}

static void on_city_tap(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd;
    long idx = lmsg0(sender, "tag");
    if (idx >= 0 && idx < kCityCount) fetch_weather((int)idx);
}

static void on_refresh(id self, SEL _cmd, id sender) {
    (void)self; (void)_cmd; (void)sender;
    fetch_weather(g_city_idx);
}

static void vc_view_did_load(id self, SEL _cmd) {
    (void)_cmd;
    struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel_registerName("viewDidLoad"));

    id root = msg0(self, "view");
    vmsg1(root, "setBackgroundColor:", make_color(0.06, 0.16, 0.34, 1.0));
    id safe = msg0(root, "safeAreaLayoutGuide");

    id col = make_stack(1, 12.0);
    vmsg1(root, "addSubview:", col);
    pin_eq(msg0(col, "topAnchor"), msg0(safe, "topAnchor"), 14.0);
    pin_eq(msg0(col, "leadingAnchor"), msg0(safe, "leadingAnchor"), 18.0);
    pin_eq(msg0(col, "trailingAnchor"), msg0(safe, "trailingAnchor"), -18.0);

    id top_row = make_stack(0, 8.0);
    vmsg1(top_row, "addArrangedSubview:",
          make_label("Weather", 18.0, 0.5, make_color(0.74, 0.88, 1.0, 1.0), 1, 0));
    id ref_b = make_button("Refresh", make_color(0.14, 0.34, 0.62, 1.0), make_color(1, 1, 1, 1),
                           13.0, 0.5, 14.0, 0, self, "onRefresh:");
    pin_const_eq(msg0(ref_b, "widthAnchor"), 78.0);
    pin_const_eq(msg0(ref_b, "heightAnchor"), 32.0);
    vmsg1(top_row, "addArrangedSubview:", ref_b);
    vmsg1(col, "addArrangedSubview:", top_row);

    g_city_lbl = make_label("New York", 34.0, 0.4, make_color(1, 1, 1, 1), 1, 1);
    g_temp_lbl = make_label("--°", 80.0, -0.35, make_color(1, 1, 1, 1), 1, 1);
    g_cond_lbl = make_label("Loading...", 20.0, 0.3, make_color(0.84, 0.92, 1.0, 1.0), 1, 1);
    g_detail_lbl = make_label("", 14.0, 0.2, make_color(0.72, 0.84, 0.98, 1.0), 1, 1);
    vmsg1(col, "addArrangedSubview:", g_city_lbl);
    vmsg1(col, "addArrangedSubview:", g_temp_lbl);
    vmsg1(col, "addArrangedSubview:", g_cond_lbl);
    vmsg1(col, "addArrangedSubview:", g_detail_lbl);

    /* City switcher pills (2 rows) */
    id crow1 = make_stack(0, 6.0); vmsg1_i(crow1, "setDistribution:", 1);
    id crow2 = make_stack(0, 6.0); vmsg1_i(crow2, "setDistribution:", 1);
    for (int i = 0; i < kCityCount; i++) {
        g_city_btns[i] = make_button(kWeatherCities[i].name, make_color(0.11, 0.24, 0.44, 0.85),
                                     make_color(1, 1, 1, 1), 12.0, 0.4, 12.0, i, self, "onCityTap:");
        pin_const_eq(msg0(g_city_btns[i], "heightAnchor"), 32.0);
        vmsg1(i < 4 ? crow1 : crow2, "addArrangedSubview:", g_city_btns[i]);
    }
    vmsg1(col, "addArrangedSubview:", crow1);
    vmsg1(col, "addArrangedSubview:", crow2);

    vmsg1(col, "addArrangedSubview:",
          make_label("5-DAY FORECAST", 12.0, 0.6, make_color(0.68, 0.84, 1.0, 1.0), 1, 0));
    g_forecast_stack = make_stack(1, 8.0);
    vmsg1(col, "addArrangedSubview:", g_forecast_stack);

    fetch_weather(0);
}

IOS27_DEFINE_APP_BOILERPLATE(wx, "IOS27WeatherViewController")

int main(int argc, char *argv[]) {
    setvbuf(stderr, NULL, _IONBF, 0);
    Class vc_cls = objc_allocateClassPair(objc_getClass("UIViewController"), "IOS27WeatherViewController", 0);
    class_addMethod(vc_cls, sel_registerName("viewDidLoad"), (IMP)vc_view_did_load, "v@:");
    class_addMethod(vc_cls, sel_registerName("onCityTap:"), (IMP)on_city_tap, "v@:@");
    class_addMethod(vc_cls, sel_registerName("onRefresh:"), (IMP)on_refresh, "v@:@");
    objc_registerClassPair(vc_cls);
    return wx_run_app(argc, argv, "IOS27WeatherSceneDelegate", "IOS27WeatherAppDelegate");
}
