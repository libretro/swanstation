#include "libretro_options.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <libretro.h>

extern retro_environment_t g_retro_environment_callback;

const char *libretro_option_string(const char *section, const char *key, const char *default_value)
{
   struct retro_variable variable;
   char name[128];

   strlcpy(name, "swanstation_", sizeof(name));
   strlcat(name, section, sizeof(name));
   strlcat(name, "_", sizeof(name));
   strlcat(name, key, sizeof(name));

   variable.key   = name;
   variable.value = NULL;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_VARIABLE, &variable) || !variable.value)
      return default_value;
   return variable.value;
}

/* What follows the number is not looked at, as in "4x" or "4-ssaa". */
int libretro_option_int(const char *section, const char *key, int default_value)
{
   const char *text = libretro_option_string(section, key, NULL);
   char *end;
   long value;

   if (!text || (*text != '-' && (*text < '0' || *text > '9')))
      return default_value;

   errno = 0;
   value = strtol(text, &end, 10);
   if (end == text || errno == ERANGE || value < INT_MIN || value > INT_MAX)
      return default_value;
   return (int)value;
}

float libretro_option_float(const char *section, const char *key, float default_value)
{
   const char *text = libretro_option_string(section, key, NULL);
   return text ? (float)strtod(text, NULL) : default_value;
}

bool libretro_option_bool(const char *section, const char *key, bool default_value)
{
   const char *text = libretro_option_string(section, key, NULL);
   return text ? (strcasecmp(text, "true") == 0 || strcasecmp(text, "1") == 0) : default_value;
}
