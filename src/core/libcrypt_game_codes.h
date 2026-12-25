#ifndef SWANSTATION_CORE_LIBCRYPT_GAME_CODES_H
#define SWANSTATION_CORE_LIBCRYPT_GAME_CODES_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Whether a game is protected with LibCrypt, and so needs the sub-channel of
 * its disc. code is like "SLES-01226". */
bool libcrypt_is_game_code(const char *code);

RETRO_END_DECLS

#endif
