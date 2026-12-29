/* hostcfg.c: the general tgvm.ini settings (see hostcfg.h) */
#include "hostcfg.h"

host_cfg cfg;
const char *const disp_names[3] = { "windowed", "borderless", "fullscreen" };
const char *const scale_names[3] = { "sharp", "smooth", "pixel" };

ini_item host_items[] = {
    { .key = "display", .kind = INI_CHOICE, .value = &cfg.display, .def = DISP_WINDOWED, .names = disp_names, .nnames = 3,
      .comment = "; Top Gun: Fire at Will - Windows host settings\n"
                 "; display: windowed, borderless (full screen at desktop resolution) or fullscreen (sets the monitor to width x height)\n"
                 "; Alt+Enter switches between windowed and full screen while playing\n" },
    { .key = "width", .kind = INI_INT, .value = &cfg.width, .def = 0,
      .comment = "; window size (windowed) or screen resolution (fullscreen); 0 = automatic\n" },
    { .key = "height", .kind = INI_INT, .value = &cfg.height, .def = 0 },
    { .key = "scaling", .kind = INI_CHOICE, .value = &cfg.scaling, .def = SCALE_SHARP, .names = scale_names, .nnames = 3,
      .comment = "; scaling: sharp (crisp pixels, even at odd sizes), smooth (soft), pixel (nearest neighbour)\n" },
    { .key = "vsync", .kind = INI_ONOFF, .value = &cfg.vsync, .def = 1,
      .comment = "; vsync: on = no tearing, frames timed to the display; off = frames timed by fps_cap\n" },
    { .key = "fps_cap", .kind = INI_INT, .value = &cfg.fps_cap, .def = 0,
      .comment = "; fps_cap: 0 = match the display (60 with vsync off); the flight model needs a cap\n" },
    { .key = "volume", .kind = INI_REAL, .value = &cfg.volume, .def = 1.0, .format = "%.2f",
      .comment = "; volume: 0.0 to 2.0, applied on top of the game's own volume settings\n" },
    { .key = "stick_rate", .kind = INI_REAL, .value = &cfg.stick_hz, .def = 20, .format = "%g",
      .comment = "; stick_rate: keyboard stick response, as the original at this many frames per second\n" },
    { .key = "audio_filter", .kind = INI_REAL, .value = &cfg.filter_hz, .def = 8000, .format = "%g",
      .comment = "; audio_filter: soften 8-bit sound like the original card's output (Hz, 0 = off)\n" },
    { .key = "movie_scanlines", .kind = INI_OFFON, .value = &cfg.movie_fill, .def = 1, .added = 1,
      .comment = "; movie_scanlines: on = the original black lines between video lines, off = fill them in\n" },
    { .key = "superhi", .kind = INI_ONOFF, .value = &cfg.superhi, .def = 1, .added = 1,
      .comment = "; superhi: on = the game's sharper terrain at 640x480 (its SUPERHI option), off = the normal terrain\n" },
};
const int host_nitems = INI_COUNT(host_items);
