#include "embedded_shaders.h"

#include <stdlib.h>

#include <TargetConditionals.h>

#include <7z/r7z_lzma.h>

struct mtl_air_group
{
  uint32_t offset;
  uint32_t packed_size;
  uint32_t sizes[2]; /* of iOS and tvOS, and of macOS after them */
  uint32_t first;
};

#include "embedded_air.inc"

bool mtl_air_unpack(mtl_air_t* air, unsigned group)
{
  const struct mtl_air_group* from = &mtl_air_groups[group];
  /* A stream can be left off after what is wanted. */
#if TARGET_OS_IPHONE
  const uint32_t skip = 0;
  const uint32_t size = from->sizes[0];
#else
  const uint32_t skip = from->sizes[0];
  const uint32_t size = from->sizes[0] + from->sizes[1];
#endif
  rlzma_dec_t* decoder = (rlzma_dec_t*)malloc(sizeof(*decoder));
  bool ok;

  air->memory = (uint8_t*)malloc(size);
  ok = decoder && air->memory && rlzma_dec_init(decoder, mtl_air_props) == RLZMA_OK &&
       rlzma_dec_decode(decoder, air->memory, size, (const uint8_t*)mtl_air_stream + from->offset,
                        from->packed_size) == RLZMA_OK;
  free(decoder);
  if (!ok)
  {
    mtl_air_free(air);
    return false;
  }
  air->libraries = air->memory + skip;
  air->first = from->first;
  air->count = ((group + 1u < MTL_AIR_GROUP_COUNT) ? mtl_air_groups[group + 1u].first : (uint32_t)MTL_SH_COUNT) -
               from->first;
  return true;
}

void mtl_air_free(mtl_air_t* air)
{
  free(air->memory);
  air->memory = NULL;
  air->libraries = NULL;
  air->first = 0;
  air->count = 0;
}

const uint8_t* mtl_air_library(const mtl_air_t* air, unsigned id, size_t* size, const char** name)
{
  const uint8_t* library = air->libraries;
  uint32_t i;
  if (id < air->first || id >= air->first + air->count)
    return NULL;
  for (i = air->first; i < id; i++)
    library += mtl_air_sizes[i];
  *size = mtl_air_sizes[id];
  *name = mtl_air_names[id];
  return library;
}
