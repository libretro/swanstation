#include "image.h"
#include "file_system.h"
#include <formats/image.h>

namespace Common {
bool LoadImageFromFile(Common::RGBA8Image* image, const char* filename)
{
  /* The file is decoded from its mapping where the VFS has one, and the
   * decoder's texels are handed to the image as they are. */
  FileSystem::BorrowedFile file;
  struct texture_image decoded = {};
  bool loaded;

  if (!FileSystem::BorrowFile(&file, filename))
    return false;

  decoded.supports_rgba = true;
  loaded = (file.size > 0) && image_texture_load_buffer(&decoded, image_texture_get_type(filename),
                                                       const_cast<uint8_t*>(file.data), file.size);
  FileSystem::ReturnFile(&file);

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
