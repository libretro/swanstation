#include "image.h"
#include <formats/image.h>
#include <streams/file_stream.h>

namespace Common {
bool LoadImageFromFile(Common::RGBA8Image* image, const char* filename)
{
  /* The file is decoded from its mapping where the VFS has one, and the
   * decoder's texels are handed to the image as they are. */
  void* file_data = nullptr;
  int64_t file_len = 0;
  RFILE* mapped = nullptr;
  struct texture_image decoded = {};
  bool loaded;

  if (!filestream_read_file_or_map(filename, &file_data, &file_len, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS,
                                   &mapped))
    return false;

  decoded.supports_rgba = true;
  loaded = (file_len > 0) && image_texture_load_buffer(&decoded, image_texture_get_type(filename), file_data,
                                                       static_cast<size_t>(file_len));

  if (mapped)
    filestream_close(mapped);
  else
    std::free(file_data);

  if (!loaded)
    return false;

  if (!decoded.pixels || decoded.width == 0 || decoded.height == 0)
  {
    image_texture_free(&decoded);
    return false;
  }

  image->Adopt(decoded.width, decoded.height, decoded.pixels);
  return true;
}

} // namespace Common
