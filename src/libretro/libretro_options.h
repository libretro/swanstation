#ifndef SWANSTATION_LIBRETRO_OPTIONS_H
#define SWANSTATION_LIBRETRO_OPTIONS_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The frontend's value of the option swanstation_<section>_<key>, or
 * default_value if it has none or one that does not parse. Text is the
 * frontend's and good until the option is asked for again. */
int         libretro_option_int(const char *section, const char *key, int default_value);
float       libretro_option_float(const char *section, const char *key, float default_value);
bool        libretro_option_bool(const char *section, const char *key, bool default_value);
const char *libretro_option_string(const char *section, const char *key, const char *default_value);

RETRO_END_DECLS

#endif
