#pragma once
#include "types.h"
#include <cstdlib>

namespace Common {

/* A width x height image of 32-bit texels in memory order R,G,B,A. The
 * texels are either borrowed from storage that outlives the image, or
 * a malloc'd block the image has adopted and frees. They are never
 * copied. */
class RGBA8Image
{
public:
  RGBA8Image() = default;
  RGBA8Image(const RGBA8Image&) = delete;
  RGBA8Image& operator=(const RGBA8Image&) = delete;

  RGBA8Image(RGBA8Image&& move)
    : m_pixels(move.m_pixels), m_owned(move.m_owned), m_width(move.m_width), m_height(move.m_height)
  {
    move.m_pixels = nullptr;
    move.m_owned = nullptr;
    move.m_width = 0;
    move.m_height = 0;
  }

  RGBA8Image& operator=(RGBA8Image&& move)
  {
    if (this != &move)
    {
      std::free(m_owned);
      m_pixels = move.m_pixels;
      m_owned = move.m_owned;
      m_width = move.m_width;
      m_height = move.m_height;
      move.m_pixels = nullptr;
      move.m_owned = nullptr;
      move.m_width = 0;
      move.m_height = 0;
    }
    return *this;
  }

  ~RGBA8Image() { std::free(m_owned); }

  ALWAYS_INLINE bool IsValid() const { return (m_width > 0 && m_height > 0); }
  ALWAYS_INLINE uint32_t GetWidth() const { return m_width; }
  ALWAYS_INLINE uint32_t GetHeight() const { return m_height; }
  ALWAYS_INLINE uint32_t GetByteStride() const { return (sizeof(uint32_t) * m_width); }
  ALWAYS_INLINE const uint32_t* GetPixels() const { return m_pixels; }

  /* Texels that stay valid for as long as the image is used. */
  void Borrow(uint32_t width, uint32_t height, const uint32_t* pixels)
  {
    std::free(m_owned);
    m_owned = nullptr;
    m_pixels = pixels;
    m_width = width;
    m_height = height;
  }

  /* A malloc'd block of texels, the image's to free from here on. */
  void Adopt(uint32_t width, uint32_t height, uint32_t* pixels)
  {
    std::free(m_owned);
    m_owned = pixels;
    m_pixels = pixels;
    m_width = width;
    m_height = height;
  }

private:
  const uint32_t* m_pixels = nullptr;
  uint32_t* m_owned = nullptr;
  uint32_t m_width = 0;
  uint32_t m_height = 0;
};

bool LoadImageFromFile(Common::RGBA8Image* image, const char* filename);

} // namespace Common
