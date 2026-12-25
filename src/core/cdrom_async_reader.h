#pragma once
#include "common/cd_image.h"
#include "types.h"
#include <array>
#include <memory>
#include <vector>
#include <string>

/* An image and its release, for the owners still held in C++. */
struct CDImageDeleter
{
  void operator()(cd_image_t* image) const { cd_image_destroy(image); }
};
typedef std::unique_ptr<cd_image_t, CDImageDeleter> CDImagePtr;

static inline std::string CDImageMetadata(const cd_image_t* image, const char* type)
{
  std::string value(2047, '\0');
  value.resize(cd_image_get_metadata(image, type, &value[0], value.size() + 1));
  return value;
}

static inline std::string CDImageSubImageMetadata(const cd_image_t* image, uint32_t index, const char* type)
{
  std::string value(4095, '\0');
  value.resize(cd_image_get_sub_image_metadata(image, index, type, &value[0], value.size() + 1));
  return value;
}

class CDROMAsyncReader
{
public:
  using SectorBuffer = std::array<uint8_t, CD_RAW_SECTOR_SIZE>;

  struct BufferSlot
  {
    cd_lba_t lba;
    SectorBuffer data;
    cd_subchannel_q_t subq;
    bool result;
  };

  CDROMAsyncReader();
  ~CDROMAsyncReader();

  cd_lba_t GetLastReadSector() const { return m_buffers[m_buffer_front].lba; }
  const SectorBuffer& GetSectorBuffer() const { return m_buffers[m_buffer_front].data; }
  const cd_subchannel_q_t& GetSectorSubQ() const { return m_buffers[m_buffer_front].subq; }
  uint32_t GetReadaheadCount() const { return static_cast<uint32_t>(m_buffers.size()); }

  bool HasMedia() const { return static_cast<bool>(m_media); }
  const cd_image_t* GetMedia() const { return m_media.get(); }
  const char* GetMediaFileName() const { return m_media->filename; }

  bool IsUsingThread() const { return static_cast<bool>(m_thread); }
  void StartThread(uint32_t readahead_count = 8);
  void StopThread();

  void SetMedia(CDImagePtr media);
  CDImagePtr RemoveMedia();

  void QueueReadSector(cd_lba_t lba);

  bool WaitForReadToComplete();

  /// Bypasses the sector cache and reads directly from the image.
  bool ReadSectorUncached(cd_lba_t lba, cd_subchannel_q_t* subq, SectorBuffer* data);

private:
  struct ThreadState;
  enum class Op : uint8_t;

  static void WorkerThreadEntryPoint(void* userdata);
  void WorkerThread(ThreadState* t);
  void RunOnWorker(Op op, cd_lba_t lba, cd_subchannel_q_t* subq, SectorBuffer* data,
                   CDImagePtr* media);
  void ReadSectorNonThreaded(cd_lba_t lba);
  bool InternalReadSectorUncached(cd_lba_t lba, cd_subchannel_q_t* subq, SectorBuffer* data);

  CDImagePtr m_media;

  std::vector<BufferSlot> m_buffers;
  uint32_t m_buffer_front = 0;

  /* Without the thread: whether m_buffers holds a sector. */
  bool m_sector_valid = false;

  std::unique_ptr<ThreadState> m_thread;
};
