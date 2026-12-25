#include "cdrom.h"
#include "common/cd_image.h"
#include "common/platform.h"
#include "common/state_wrapper.h"
#include "dma.h"
#include "interrupt_controller.h"
#include "settings.h"
#include "spu.h"
#include "system.h"
#include <cmath>
#include <cstring>
#if defined(CPU_X64)
#include <emmintrin.h>
#endif

struct CommandInfo
{
  const char* name;
  uint8_t expected_parameters;
};

static CommandInfo s_command_info[256] = {
  {"Sync", 0},       {"Getstat", 0},   {"Setloc", 3},  {"Play", 0},     {"Forward", 0}, {"Backward", 0},
  {"ReadN", 0},      {"MotorOn", 0},   {"Stop", 0},    {"Pause", 0},    {"Reset", 0},   {"Mute", 0},
  {"Demute", 0},     {"Setfilter", 2}, {"Setmode", 1}, {"Getparam", 0}, {"GetlocL", 0}, {"GetlocP", 0},
  {"SetSession", 1}, {"GetTN", 0},     {"GetTD", 1},   {"SeekL", 0},    {"SeekP", 0},   {"SetClock", 0},
  {"GetClock", 0},   {"Test", 1},      {"GetID", 0},   {"ReadS", 0},    {"Init", 0},    {"GetQ", 2},
  {"ReadTOC", 0},    {"VideoCD", 6},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0},  {"Unknown", 0}, {"Unknown", 0},
  {"Unknown", 0},    {"Unknown", 0},   {"Unknown", 0}, {"Unknown", 0}};

CDROM g_cdrom;

CDROM::CDROM() = default;

CDROM::~CDROM() = default;

void CDROM::Initialize()
{
  timing_event_init(&m_command_event, "CDROM Command Event", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<CDROM*>(param)->ExecuteCommand(ticks_late); },
    this, false);
  timing_event_init(&m_command_second_response_event, "CDROM Command Second Response Event", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) {
      static_cast<CDROM*>(param)->ExecuteCommandSecondResponse(ticks_late);
    },
    this, false);
  timing_event_init(&m_drive_event, "CDROM Drive Event", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<CDROM*>(param)->ExecuteDrive(ticks_late); },
    this, false);

  if (g_settings.cdrom_readahead_sectors > 0)
    m_reader.StartThread(g_settings.cdrom_readahead_sectors);

  Reset();
}

void CDROM::Shutdown()
{
  m_shell_open = false;
  timing_event_shutdown(&m_command_event);
  timing_event_shutdown(&m_command_second_response_event);
  timing_event_shutdown(&m_drive_event);
  m_reader.StopThread();
  m_reader.RemoveMedia();
}

void CDROM::Reset()
{
  m_command = Command::None;
  timing_event_deactivate(&m_command_event);
  ClearCommandSecondResponse();
  ClearDriveState();
  m_status.bits = 0;
  m_secondary_status.bits = 0;
  m_secondary_status.motor_on = CanReadMedia();
  m_secondary_status.shell_open = m_shell_open;
  m_mode.bits = 0;
  m_mode.read_raw_sector = true;
  m_interrupt_enable_register = INTERRUPT_REGISTER_MASK;
  m_interrupt_flag_register = 0;
  m_pending_async_interrupt = 0;
  m_setloc_position = {};
  m_seek_start_lba = 0;
  m_seek_end_lba = 0;
  m_setloc_pending = false;
  m_read_after_seek = false;
  m_play_after_seek = false;
  m_muted = false;
  m_adpcm_muted = false;
  m_xa_filter_file_number = 0;
  m_xa_filter_channel_number = 0;
  m_xa_current_file_number = 0;
  m_xa_current_channel_number = 0;
  m_xa_current_set = false;
  std::memset(&m_last_sector_header, 0, sizeof(m_last_sector_header));
  std::memset(&m_last_sector_subheader, 0, sizeof(m_last_sector_subheader));
  m_last_sector_header_valid = false;
  m_last_subq = {};
  m_last_cdda_report_frame_nibble = 0xFF;

  m_next_cd_audio_volume_matrix[0][0] = 0x80;
  m_next_cd_audio_volume_matrix[0][1] = 0x00;
  m_next_cd_audio_volume_matrix[1][0] = 0x00;
  m_next_cd_audio_volume_matrix[1][1] = 0x80;
  m_cd_audio_volume_matrix = m_next_cd_audio_volume_matrix;
  ResetAudioDecoder();

  m_param_fifo.Clear();
  m_response_fifo.Clear();
  m_async_response_fifo.Clear();
  m_data_fifo.Clear();

  m_current_read_sector_buffer = 0;
  m_current_write_sector_buffer = 0;
  for (uint32_t i = 0; i < NUM_SECTOR_BUFFERS; i++)
  {
    m_sector_buffers[i].data.fill(0);
    m_sector_buffers[i].size = 0;
  }

  UpdateStatusRegister();

  SetHoldPosition(0, true);
}

void CDROM::SoftReset(TickCount ticks_late)
{
  const bool was_double_speed = m_mode.double_speed;

  ClearCommandSecondResponse();
  ClearDriveState();
  m_secondary_status.bits = 0;
  m_secondary_status.motor_on = CanReadMedia();
  m_secondary_status.shell_open = m_shell_open;
  m_mode.bits = 0;
  m_mode.read_raw_sector = true;
  m_pending_async_interrupt = 0;
  m_setloc_position = {};
  m_setloc_pending = false;
  m_read_after_seek = false;
  m_play_after_seek = false;
  m_muted = false;
  m_adpcm_muted = false;
  m_last_cdda_report_frame_nibble = 0xFF;

  ResetAudioDecoder();

  m_param_fifo.Clear();
  m_async_response_fifo.Clear();
  m_data_fifo.Clear();

  m_current_read_sector_buffer = 0;
  m_current_write_sector_buffer = 0;
  for (uint32_t i = 0; i < NUM_SECTOR_BUFFERS; i++)
  {
    m_sector_buffers[i].data.fill(0);
    m_sector_buffers[i].size = 0;
  }

  UpdateStatusRegister();

  if (HasMedia())
  {
    const TickCount toc_read_ticks = GetTicksForTOCRead();
    const TickCount speed_change_ticks = was_double_speed ? GetTicksForSpeedChange() : 0;
    const TickCount seek_ticks = (m_current_lba != 0) ? GetTicksForSeek(0) : 0;
    const TickCount total_ticks = toc_read_ticks + speed_change_ticks + seek_ticks - ticks_late;

    if (m_current_lba != 0)
    {
      m_drive_state = DriveState::SeekingImplicit;
      timing_event_set_interval_and_schedule(&m_drive_event, total_ticks);
      m_requested_lba = 0;
      m_reader.QueueReadSector(m_requested_lba);
      m_seek_start_lba = m_current_lba;
      m_seek_end_lba = 0;
    }
    else
    {
      m_drive_state = DriveState::ChangingSpeedOrTOCRead;
      timing_event_schedule(&m_drive_event, total_ticks);
    }
  }
}

bool CDROM::DoState(state_wrapper_t* sw)
{
  STATE_DO(sw, m_command);
  STATE_DO_EX(sw, m_command_second_response, 53, Command::None);
  STATE_DO(sw, m_drive_state);
  STATE_DO(sw, m_status.bits);
  STATE_DO(sw, m_secondary_status.bits);
  /* Media is restored before this runs; older states imply an open tray when empty. */
  STATE_DO_BOOL_EX(sw, m_shell_open, 56, !HasMedia());
  STATE_DO(sw, m_mode.bits);

  bool current_double_speed = m_mode.double_speed;
  state_do_bool(sw, &current_double_speed);

  STATE_DO(sw, m_interrupt_enable_register);
  STATE_DO(sw, m_interrupt_flag_register);
  STATE_DO(sw, m_pending_async_interrupt);
  STATE_DO(sw, m_setloc_position);
  STATE_DO(sw, m_current_lba);
  STATE_DO(sw, m_seek_start_lba);
  STATE_DO(sw, m_seek_end_lba);
  STATE_DO_EX(sw, m_physical_lba, 49, m_current_lba);
  STATE_DO_EX(sw, m_physical_lba_update_tick, 49, static_cast<uint32_t>(0));
  STATE_DO_EX(sw, m_physical_lba_update_carry, 54, static_cast<uint32_t>(0));
  state_do_bool(sw, &m_setloc_pending);
  state_do_bool(sw, &m_read_after_seek);
  state_do_bool(sw, &m_play_after_seek);
  state_do_bool(sw, &m_muted);
  state_do_bool(sw, &m_adpcm_muted);
  STATE_DO(sw, m_xa_filter_file_number);
  STATE_DO(sw, m_xa_filter_channel_number);
  STATE_DO(sw, m_xa_current_file_number);
  STATE_DO(sw, m_xa_current_channel_number);
  STATE_DO(sw, m_xa_current_set);
  state_do_bytes(sw, &m_last_sector_header, sizeof(m_last_sector_header));
  state_do_bytes(sw, &m_last_sector_subheader, sizeof(m_last_sector_subheader));
  state_do_bool(sw, &m_last_sector_header_valid);
  state_do_bytes(sw, &m_last_subq, sizeof(m_last_subq));
  STATE_DO(sw, m_last_cdda_report_frame_nibble);
  STATE_DO(sw, m_play_track_number_bcd);
  STATE_DO(sw, m_async_command_parameter);

  STATE_DO_EX(sw, m_fast_forward_rate, 49, static_cast<int8_t>(0));

  STATE_DO(sw, m_cd_audio_volume_matrix);
  STATE_DO(sw, m_next_cd_audio_volume_matrix);
  STATE_DO(sw, m_xa_last_samples);
  STATE_DO(sw, m_xa_resample_ring_buffer);
  STATE_DO(sw, m_xa_resample_p);
  STATE_DO(sw, m_xa_resample_sixstep);
  DoStateFIFO(sw, &m_param_fifo);
  DoStateFIFO(sw, &m_response_fifo);
  DoStateFIFO(sw, &m_async_response_fifo);
  DoStateFIFO(sw, &m_data_fifo);

  STATE_DO(sw, m_current_read_sector_buffer);
  STATE_DO(sw, m_current_write_sector_buffer);
  for (uint32_t i = 0; i < NUM_SECTOR_BUFFERS; i++)
  {
    state_do_bytes(sw, m_sector_buffers[i].data.data(), m_sector_buffers[i].data.size());
    STATE_DO(sw, m_sector_buffers[i].size);
  }

  DoStateFIFO(sw, &m_audio_fifo);
  STATE_DO(sw, m_requested_lba);

  if (sw->reading)
  {
    if (m_xa_resample_p >= XA_RESAMPLE_RING_BUFFER_SIZE || m_current_read_sector_buffer >= NUM_SECTOR_BUFFERS ||
        m_current_write_sector_buffer >= NUM_SECTOR_BUFFERS)
    {
      return false;
    }
    for (const SectorBuffer& sb : m_sector_buffers)
    {
      if (sb.size > RAW_SECTOR_OUTPUT_SIZE)
        return false;
    }

    if (m_reader.HasMedia())
      m_reader.QueueReadSector(m_requested_lba);
    else if (IsSeeking() || IsReadingOrPlaying())
      return false; /* There is nothing to read. */
    UpdateCommandEvent();
    timing_event_set_state(&m_drive_event, !IsDriveIdle());

    // Time will get fixed up later.
    timing_event_set_state(&m_command_second_response_event, m_command_second_response != Command::None);
  }

  return !sw->error;
}

bool CDROM::IsMediaPS1Disc() const
{
  if (!m_reader.HasMedia())
    return false;

  // Check for a data track as the first track.
  if (CD_IMAGE_TRACK(m_reader.GetMedia(), 1)->mode == CD_TRACK_AUDIO)
    return false;

  return true;
}

bool CDROM::DoesMediaRegionMatchConsole() const
{
  if (!g_settings.cdrom_region_check)
    return true;

  return System::GetRegion() == System::GetConsoleRegionForDiscRegion(m_disc_region);
}

void CDROM::InsertMedia(CDImagePtr media)
{
  if (CanReadMedia())
    RemoveMedia(true);
  m_shell_open = false;

  // set the region from the system area of the disc
  m_disc_region = System::GetRegionForImage(media.get());

  // motor automatically spins up
  if (m_drive_state != DriveState::ShellOpening)
    StartMotor();

  m_reader.SetMedia(std::move(media));
  SetHoldPosition(0, true);
}

CDImagePtr CDROM::RemoveMedia(bool for_disc_swap)
{
  if (!HasMedia() && m_shell_open)
    return nullptr;
  m_shell_open = true;

  // Add an additional two seconds to the disc swap, some games don't like it happening too quickly.
  TickCount stop_ticks = GetTicksForStop(true);
  if (for_disc_swap)
    stop_ticks += System::ScaleTicksToOverclock(System::MASTER_CLOCK * 2);

  CDImagePtr image = m_reader.RemoveMedia();

  m_last_sector_header_valid = false;

  m_secondary_status.motor_on = false;
  m_secondary_status.shell_open = true;
  m_secondary_status.ClearActiveBits();
  m_disc_region = DiscRegion::Other;

  // If the drive was doing anything, we need to abort the command.
  ClearDriveState();
  ClearCommandSecondResponse();
  m_command = Command::None;
  timing_event_deactivate(&m_command_event);

  // The console sends an interrupt when the shell is opened regardless of whether a command was executing.
  if (HasPendingAsyncInterrupt())
    ClearAsyncInterrupt();
  SendAsyncErrorResponse(STAT_ERROR, 0x08);

  // Begin spin-down timer, we can't swap the new disc in immediately for some games (e.g. Metal Gear Solid).
  if (for_disc_swap)
  {
    m_drive_state = DriveState::ShellOpening;
    timing_event_set_interval_and_schedule(&m_drive_event, stop_ticks);
  }

  return image;
}

void CDROM::SetReadaheadSectors(uint32_t readahead_sectors)
{
  const bool want_thread = (readahead_sectors > 0);
  if (want_thread == m_reader.IsUsingThread() && m_reader.GetReadaheadCount() == readahead_sectors)
    return;

  if (want_thread)
    m_reader.StartThread(readahead_sectors);
  else
    m_reader.StopThread();

  if (HasMedia())
    m_reader.QueueReadSector(m_requested_lba);
}

void CDROM::CPUClockChanged()
{
  // reschedule the disc read event
  if (IsReadingOrPlaying())
    m_drive_event.interval = GetTicksForRead();
}

uint8_t CDROM::ReadRegister(uint32_t offset)
{
  switch (offset)
  {
    case 0: // status register
      return m_status.bits;

    case 1: // always response FIFO
    {
      if (m_response_fifo.IsEmpty())
        return 0x00;

      const uint8_t value = m_response_fifo.Pop();
      UpdateStatusRegister();
      return value;
    }

    case 2: // always data FIFO
    {
      /* An empty FIFO reads as zero; popping it would wrap the size and wedge the FIFO. */
      if (m_data_fifo.IsEmpty())
        return 0x00;

      const uint8_t value = m_data_fifo.Pop();
      UpdateStatusRegister();
      return value;
    }

    case 3:
    {
      if (m_status.index & 1)
        return m_interrupt_flag_register | ~INTERRUPT_REGISTER_MASK;
      return m_interrupt_enable_register | ~INTERRUPT_REGISTER_MASK;
    }
    break;
  }

  return 0;
}

void CDROM::WriteRegister(uint32_t offset, uint8_t value)
{
  if (offset == 0)
  {
    m_status.bits = (m_status.bits & static_cast<uint8_t>(~3)) | (value & uint8_t(3));
    return;
  }

  const uint32_t reg = (m_status.index * 3u) + (offset - 1);
  switch (reg)
  {
    case 0:
    {
      BeginCommand(static_cast<Command>(value));
      return;
    }

    case 1:
    {
      if (m_param_fifo.IsFull())
        m_param_fifo.RemoveOne();

      m_param_fifo.Push(value);
      UpdateStatusRegister();
      return;
    }

    case 2:
    {
      const RequestRegister rr{value};
      if (rr.BFRD)
        LoadDataFIFO();
      else
        m_data_fifo.Clear();

      UpdateStatusRegister();
      return;
    }


    case 4:
    {
      m_interrupt_enable_register = value & INTERRUPT_REGISTER_MASK;
      UpdateInterruptRequest();
      return;
    }

    case 5:
    {
      m_interrupt_flag_register &= ~(value & INTERRUPT_REGISTER_MASK);
      if (m_interrupt_flag_register == 0)
      {
        if (HasPendingAsyncInterrupt())
          DeliverAsyncInterrupt();
        else
          UpdateCommandEvent();
      }

      // Bit 6 clears the parameter FIFO.
      if (value & 0x40)
      {
        m_param_fifo.Clear();
        UpdateStatusRegister();
      }

      return;
    }

    case 7:
    {
      m_next_cd_audio_volume_matrix[0][0] = value;
      return;
    }

    case 8:
    {
      m_next_cd_audio_volume_matrix[0][1] = value;
      return;
    }

    case 9:
    {
      m_next_cd_audio_volume_matrix[1][1] = value;
      return;
    }

    case 10:
    {
      m_next_cd_audio_volume_matrix[1][0] = value;
      return;
    }

    case 11:
    {

      const bool adpcm_muted = static_cast<bool>(value & uint8_t(0x01));
      if (adpcm_muted != m_adpcm_muted ||
          (value & 0x20 && std::memcmp(m_cd_audio_volume_matrix.data(), m_next_cd_audio_volume_matrix.data(),
                                       sizeof(m_cd_audio_volume_matrix)) != 0))
      {
        if (HasPendingDiscEvent())
          timing_event_invoke_early(&m_drive_event, false);
        spu_generate_pending_samples();
      }

      m_adpcm_muted = adpcm_muted;
      if (value & 0x20)
        m_cd_audio_volume_matrix = m_next_cd_audio_volume_matrix;
      return;
    }

    case 3:
    case 6:
    default:
      return;
  }
}

void CDROM::DMARead(uint32_t* words, uint32_t word_count)
{
  const uint32_t words_in_fifo = m_data_fifo.GetSize() / 4;
  if (words_in_fifo < word_count)
    std::memset(words + words_in_fifo, 0, sizeof(uint32_t) * (word_count - words_in_fifo));

  const uint32_t bytes_to_read = std::min<uint32_t>(word_count * sizeof(uint32_t), m_data_fifo.GetSize());
  m_data_fifo.PopRange(reinterpret_cast<uint8_t*>(words), bytes_to_read);
}

void CDROM::SetInterrupt(Interrupt interrupt)
{
  m_interrupt_flag_register = static_cast<uint8_t>(interrupt);
  UpdateInterruptRequest();
}

void CDROM::SetAsyncInterrupt(Interrupt interrupt)
{
  if (m_interrupt_flag_register == static_cast<uint8_t>(interrupt))
  {
    m_async_response_fifo.Clear();
    return;
  }

  m_pending_async_interrupt = static_cast<uint8_t>(interrupt);
  if (!HasPendingInterrupt())
    DeliverAsyncInterrupt();
}

void CDROM::ClearAsyncInterrupt()
{
  m_pending_async_interrupt = 0;
  m_async_response_fifo.Clear();
}

void CDROM::DeliverAsyncInterrupt()
{

  if (m_pending_async_interrupt == static_cast<uint8_t>(Interrupt::DataReady))
    m_current_read_sector_buffer = m_current_write_sector_buffer;

  m_response_fifo.Clear();
  m_response_fifo.PushFromQueue(&m_async_response_fifo);
  m_interrupt_flag_register = m_pending_async_interrupt;
  m_pending_async_interrupt = 0;
  UpdateInterruptRequest();
  UpdateStatusRegister();
  UpdateCommandEvent();
}

void CDROM::SendACKAndStat()
{
  PushResponse(&m_response_fifo, m_secondary_status.bits);
  SetInterrupt(Interrupt::ACK);
}

void CDROM::SendErrorResponse(uint8_t stat_bits /* = STAT_ERROR */, uint8_t reason /* = 0x80 */)
{
  PushResponse(&m_response_fifo, m_secondary_status.bits | stat_bits);
  PushResponse(&m_response_fifo, reason);
  SetInterrupt(Interrupt::Error);
}

void CDROM::SendAsyncErrorResponse(uint8_t stat_bits /* = STAT_ERROR */, uint8_t reason /* = 0x80 */)
{
  PushResponse(&m_async_response_fifo, m_secondary_status.bits | stat_bits);
  PushResponse(&m_async_response_fifo, reason);
  SetAsyncInterrupt(Interrupt::Error);
}

void CDROM::UpdateStatusRegister()
{
  m_status.ADPBUSY = false;
  m_status.PRMEMPTY = m_param_fifo.IsEmpty();
  m_status.PRMWRDY = !m_param_fifo.IsFull();
  m_status.RSLRRDY = !m_response_fifo.IsEmpty();
  m_status.DRQSTS = !m_data_fifo.IsEmpty();
  m_status.BUSYSTS = HasPendingCommand();

  dma_set_request(DMA_CHANNEL_CDROM, m_status.DRQSTS);
}

void CDROM::UpdateInterruptRequest()
{
  if ((m_interrupt_flag_register & m_interrupt_enable_register) == 0)
    return;

  interrupt_controller_request(INTERRUPT_CDROM);
}

bool CDROM::HasPendingDiscEvent() const
{
  return (m_drive_event.active && timing_event_ticks_until_next_execution(&m_drive_event) <= 0);
}

TickCount CDROM::GetAckDelayForCommand(Command command)
{
  if (command == Command::Init)
  {
    // Init takes longer.
    return 120000;
  }

  // Tests show that the average time to acknowledge a command is significantly higher when a disc is in the drive,
  // presumably because the controller is busy doing discy-things.
  constexpr uint32_t default_ack_delay_no_disc = 15000;
  constexpr uint32_t default_ack_delay_with_disc = 25000;
  return CanReadMedia() ? default_ack_delay_with_disc : default_ack_delay_no_disc;
}

TickCount CDROM::GetTicksForSpinUp()
{
  // 1 second
  return System::g_ticks_per_second;
}

TickCount CDROM::GetTicksForIDRead()
{
  TickCount ticks = ID_READ_TICKS;
  if (m_drive_state == DriveState::SpinningUp)
    ticks += timing_event_ticks_until_next_execution(&m_drive_event);

  return ticks;
}

TickCount CDROM::GetTicksForRead()
{
  const TickCount tps = System::g_ticks_per_second;

  if (g_settings.cdrom_read_speedup > 1 && !m_mode.cdda && !m_mode.xa_enable && m_mode.double_speed)
    return tps / (150 * g_settings.cdrom_read_speedup);

  return m_mode.double_speed ? (tps / 150) : (tps / 75);
}

TickCount CDROM::GetTicksForSeek(cd_lba_t new_lba, bool ignore_speed_change)
{
  static constexpr TickCount MIN_TICKS = 20000;

  if (g_settings.cdrom_seek_speedup == 0)
    return MIN_TICKS;

  uint32_t ticks = static_cast<uint32_t>(MIN_TICKS);
  if (IsSeeking())
    ticks += timing_event_ticks_until_next_execution(&m_drive_event);
  else
    UpdatePhysicalPosition(false);

  const uint32_t ticks_per_sector =
    m_mode.double_speed ? static_cast<uint32_t>(System::MASTER_CLOCK / 150) : static_cast<uint32_t>(System::MASTER_CLOCK / 75);
  const uint32_t ticks_per_second = static_cast<uint32_t>(System::MASTER_CLOCK);
  const cd_lba_t current_lba = m_secondary_status.motor_on ? (IsSeeking() ? m_seek_end_lba : m_physical_lba) : 0;
  const uint32_t lba_diff = static_cast<uint32_t>((new_lba > current_lba) ? (new_lba - current_lba) : (current_lba - new_lba));

  // Motor spin-up time.
  if (!m_secondary_status.motor_on)
  {
    ticks +=
      (m_drive_state == DriveState::SpinningUp) ? timing_event_ticks_until_next_execution(&m_drive_event) : GetTicksForSpinUp();
    if (m_drive_state == DriveState::ShellOpening || m_drive_state == DriveState::SpinningUp)
      ClearDriveState();
  }

  if (lba_diff < 32)
  {
    // Special case: when we land exactly on the right sector, we're already too late.
    ticks += ticks_per_sector * std::min<uint32_t>(5u, (lba_diff == 0) ? 4u : lba_diff);
  }
  else
  {
    // This is a still not a very accurate model, but it's roughly in line with the behavior of hardware tests.
    const float disc_distance = 0.2323384936f * std::log(static_cast<float>((new_lba / 4500) + 1u));

    float seconds;
    if (lba_diff <= CD_FRAMES_PER_SECOND)
    {
      // 30ms + (diff * 30ms) + (disc distance * 30ms)
      seconds = 0.03f + ((static_cast<float>(lba_diff) / static_cast<float>(CD_FRAMES_PER_SECOND)) * 0.03f) +
                (disc_distance * 0.03f);
    }
    else if (lba_diff <= CD_FRAMES_PER_MINUTE)
    {
      // 150ms + (diff * 30ms) + (disc distance * 50ms)
      seconds = 0.15f + ((static_cast<float>(lba_diff) / static_cast<float>(CD_FRAMES_PER_MINUTE)) * 0.03f) +
                (disc_distance * 0.05f);
    }
    else
    {
      // 200ms + (diff * 500ms)
      seconds = 0.2f + ((static_cast<float>(lba_diff) / static_cast<float>(72 * CD_FRAMES_PER_MINUTE)) * 0.4f);
    }

    ticks += static_cast<uint32_t>(seconds * static_cast<float>(ticks_per_second));
  }

  if (m_drive_state == DriveState::ChangingSpeedOrTOCRead && !ignore_speed_change)
  {
    // we're still reading the TOC, so add that time in
    const TickCount remaining_change_ticks = timing_event_ticks_until_next_execution(&m_drive_event);
    ticks += remaining_change_ticks;
  }

  if (g_settings.cdrom_seek_speedup > 1)
    ticks = std::min<uint32_t>(ticks / g_settings.cdrom_seek_speedup, MIN_TICKS);

  return System::ScaleTicksToOverclock(static_cast<TickCount>(ticks));
}

TickCount CDROM::GetTicksForStop(bool motor_was_on)
{
  return System::ScaleTicksToOverclock(motor_was_on ? (m_mode.double_speed ? 25000000 : 13000000) : 7000);
}

TickCount CDROM::GetTicksForSpeedChange()
{
  static constexpr uint32_t ticks_single_to_double = static_cast<uint32_t>(0.8 * static_cast<double>(System::MASTER_CLOCK));
  static constexpr uint32_t ticks_double_to_single = static_cast<uint32_t>(1.0 * static_cast<double>(System::MASTER_CLOCK));
  return System::ScaleTicksToOverclock(m_mode.double_speed ? ticks_single_to_double : ticks_double_to_single);
}

TickCount CDROM::GetTicksForTOCRead()
{
  if (!HasMedia())
    return 0;

  return System::g_ticks_per_second / 2u;
}

cd_lba_t CDROM::GetNextSectorToBeRead()
{
  if (!IsReadingOrPlaying())
    return m_current_lba;

  m_reader.WaitForReadToComplete();
  return m_reader.GetLastReadSector();
}

void CDROM::BeginCommand(Command command)
{
  TickCount ack_delay = GetAckDelayForCommand(command);

  if (HasPendingCommand())
  {
    // The behavior here is kinda.. interesting. Some commands seem to take precedence over others, for example
    // sending a Nop command followed by a GetlocP will return the GetlocP response, and the same for the inverse.
    // However, other combinations result in strange behavior, for example sending a Setloc followed by a ReadN will
    // fail with ERROR_REASON_INCORRECT_NUMBER_OF_PARAMETERS. This particular example happens in Voice Idol
    // Collection - Pool Bar Story, and the loading time is lengthened as well as audio slowing down if this
    // behavior is not correct. So, let's use a heuristic; if the number of parameters of the "old" command is
    // greater than the "new" command, empty the FIFO, which will return the error when the command executes.
    // Otherwise, override the command with the new one.
    if (s_command_info[static_cast<uint8_t>(m_command)].expected_parameters >
        s_command_info[static_cast<uint8_t>(command)].expected_parameters)
    {
      m_param_fifo.Clear();
      return;
    }

    // subtract the currently-elapsed ack ticks from the new command
    if (m_command_event.active)
    {
      const TickCount elapsed_ticks = m_command_event.interval - timing_event_ticks_until_next_execution(&m_command_event);
      ack_delay = std::max(ack_delay - elapsed_ticks, 1);
      timing_event_deactivate(&m_command_event);
    }
  }

  if (m_command_second_response != Command::None)
    ClearCommandSecondResponse();

  m_command = command;
  timing_event_set_interval_and_schedule(&m_command_event, ack_delay);
  UpdateCommandEvent();
  UpdateStatusRegister();
}

void CDROM::EndCommand()
{
  m_param_fifo.Clear();

  m_command = Command::None;
  timing_event_deactivate(&m_command_event);
  UpdateStatusRegister();
}

void CDROM::AbortCommand()
{
  m_command = Command::None;
  timing_event_deactivate(&m_command_event);
  UpdateStatusRegister();
}

void CDROM::ExecuteCommand(TickCount ticks_late)
{
  const CommandInfo& ci = s_command_info[static_cast<uint8_t>(m_command)];
  if (m_param_fifo.GetSize() < ci.expected_parameters)
  {
    SendErrorResponse(STAT_ERROR, ERROR_REASON_INCORRECT_NUMBER_OF_PARAMETERS);
    EndCommand();
    return;
  }

  if (!m_response_fifo.IsEmpty())
    m_response_fifo.Clear();

  switch (m_command)
  {
    case Command::Getstat:
    {
      // if bit 0 or 2 is set, send an additional byte
      SendACKAndStat();

      // shell open bit is cleared after sending the status
      if (!m_shell_open && m_drive_state != DriveState::ShellOpening)
        m_secondary_status.shell_open = false;

      EndCommand();
      return;
    }

    case Command::Test:
    {
      const uint8_t subcommand = m_param_fifo.Pop();
      ExecuteTestCommand(subcommand);
      return;
    }

    case Command::GetID:
    {
      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        SendACKAndStat();
        QueueCommandSecondResponse(Command::GetID, GetTicksForIDRead());
      }

      EndCommand();
      return;
    }

    case Command::ReadTOC:
    {
      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        SendACKAndStat();
        SetHoldPosition(0, true);
        QueueCommandSecondResponse(Command::ReadTOC, GetTicksForTOCRead());
      }

      EndCommand();
      return;
    }

    case Command::Setfilter:
    {
      const uint8_t file = m_param_fifo.Peek(0);
      const uint8_t channel = m_param_fifo.Peek(1);
      m_xa_filter_file_number = file;
      m_xa_filter_channel_number = channel;
      m_xa_current_set = false;
      SendACKAndStat();
      EndCommand();
      return;
    }

    case Command::Setmode:
    {
      const uint8_t mode = m_param_fifo.Peek(0);
      const bool speed_change = (mode & 0x80) != (m_mode.bits & 0x80);

      m_mode.bits = mode;
      SendACKAndStat();
      EndCommand();

      if (speed_change)
      {
        if (m_drive_state == DriveState::ChangingSpeedOrTOCRead)
        {
          // cancel the speed change if it's less than a quarter complete
          if (timing_event_ticks_until_next_execution(&m_drive_event) >= (GetTicksForSpeedChange() / 4))
            ClearDriveState();
        }
        else if (m_drive_state != DriveState::SeekingImplicit && m_drive_state != DriveState::ShellOpening)
        {
          // if we're seeking or reading, we need to add time to the current seek/read
          const TickCount change_ticks = GetTicksForSpeedChange();
          if (m_drive_state != DriveState::Idle)
            timing_event_delay(&m_drive_event, change_ticks);
          else
          {
            m_drive_state = DriveState::ChangingSpeedOrTOCRead;
            timing_event_schedule(&m_drive_event, change_ticks);
          }
        }
      }

      return;
    }

    case Command::Setloc:
    {
      const uint8_t mm = m_param_fifo.Peek(0);
      const uint8_t ss = m_param_fifo.Peek(1);
      const uint8_t ff = m_param_fifo.Peek(2);

      // MM must be BCD, SS must be BCD and <0x60, FF must be BCD and <0x75
      if (((mm & 0x0F) > 0x09) || (mm > 0x99) || ((ss & 0x0F) > 0x09) || (ss >= 0x60) || ((ff & 0x0F) > 0x09) ||
          (ff >= 0x75))
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_ARGUMENT);
      }
      else
      {
        SendACKAndStat();

        m_setloc_position.minute = PackedBCDToBinary(mm);
        m_setloc_position.second = PackedBCDToBinary(ss);
        m_setloc_position.frame = PackedBCDToBinary(ff);
        m_setloc_pending = true;
      }

      EndCommand();
      return;
    }

    case Command::SeekL:
    case Command::SeekP:
    {
      const bool logical = (m_command == Command::SeekL);

      if (IsSeeking())
        UpdatePositionWhileSeeking();

      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        SendACKAndStat();
        BeginSeeking(logical, false, false);
      }

      EndCommand();
      return;
    }

    case Command::SetSession:
    {
      const uint8_t session = m_param_fifo.Peek(0);

      if (!CanReadMedia() || m_drive_state == DriveState::Reading || m_drive_state == DriveState::Playing)
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else if (session == 0)
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_ARGUMENT);
      }
      else
      {
        SendACKAndStat();

        m_async_command_parameter = session;
        m_drive_state = DriveState::ChangingSession;
        timing_event_schedule(&m_drive_event, GetTicksForTOCRead());
      }

      EndCommand();
      return;
    }

    case Command::ReadN:
    case Command::ReadS:
    {
      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else if ((!IsMediaPS1Disc() || !DoesMediaRegionMatchConsole()) && !m_mode.cdda)
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_COMMAND);
      }
      else
      {
        SendACKAndStat();

        if ((!m_setloc_pending || CD_POSITION_TO_LBA(m_setloc_position) == GetNextSectorToBeRead()) &&
            (m_drive_state == DriveState::Reading || (IsSeeking() && m_read_after_seek)))
          m_setloc_pending = false;
        else
        {
          if (IsSeeking())
            UpdatePositionWhileSeeking();

          BeginReading();
        }
      }

      EndCommand();
      return;
    }

    case Command::Play:
    {
      const uint8_t track = m_param_fifo.IsEmpty() ? 0 : PackedBCDToBinary(m_param_fifo.Peek(0));

      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        SendACKAndStat();

        if (track == 0 && (!m_setloc_pending || CD_POSITION_TO_LBA(m_setloc_position) == GetNextSectorToBeRead()) &&
            (m_drive_state == DriveState::Playing || (IsSeeking() && m_play_after_seek)))
          m_fast_forward_rate = 0;
        else
        {
          if (IsSeeking())
            UpdatePositionWhileSeeking();

          BeginPlaying(track);
        }
      }

      EndCommand();
      return;
    }

    case Command::Forward:
    {
      if (m_drive_state != DriveState::Playing || !CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        SendACKAndStat();

        if (m_fast_forward_rate < 0)
          m_fast_forward_rate = 0;

        m_fast_forward_rate += static_cast<int8_t>(FAST_FORWARD_RATE_STEP);
        m_fast_forward_rate = std::min<int8_t>(m_fast_forward_rate, static_cast<int8_t>(MAX_FAST_FORWARD_RATE));
      }

      EndCommand();
      return;
    }

    case Command::Backward:
    {
      if (m_drive_state != DriveState::Playing || !CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        SendACKAndStat();

        if (m_fast_forward_rate > 0)
          m_fast_forward_rate = 0;

        m_fast_forward_rate -= static_cast<int8_t>(FAST_FORWARD_RATE_STEP);
        m_fast_forward_rate = std::max<int8_t>(m_fast_forward_rate, -static_cast<int8_t>(MAX_FAST_FORWARD_RATE));
      }

      EndCommand();
      return;
    }

    case Command::Pause:
    {
      SendACKAndStat();

      const bool was_reading = (m_drive_state == DriveState::Reading || m_drive_state == DriveState::Playing);
      const TickCount pause_time = was_reading ? (m_mode.double_speed ? 2000000 : 1000000) : 7000;

      if (m_drive_state == DriveState::SeekingLogical || m_drive_state == DriveState::SeekingPhysical)
      {
        // TODO: On console, this returns an error. But perhaps only during the coarse/fine seek part? Needs more
        // hardware tests.
        m_read_after_seek = false;
        m_play_after_seek = false;
        CompleteSeek();
      }
      else
      {
        // Stop reading.
        m_drive_state = DriveState::Idle;
        timing_event_deactivate(&m_drive_event);
        m_secondary_status.ClearActiveBits();
      }

      // Reset audio buffer here - control room cutscene audio repeats in Dino Crisis otherwise.
      ResetAudioDecoder();

      QueueCommandSecondResponse(Command::Pause, pause_time);

      EndCommand();
      return;
    }

    case Command::Stop:
    {
      const TickCount stop_time = GetTicksForStop(m_secondary_status.motor_on);
      SendACKAndStat();

      StopMotor();
      QueueCommandSecondResponse(Command::Stop, stop_time);

      EndCommand();
      return;
    }

    case Command::Reset:
    {
      SendACKAndStat();

      if (m_command_second_response == Command::Reset)
      {
        // still pending
        EndCommand();
        return;
      }

      if (IsSeeking())
        UpdatePositionWhileSeeking();

      SoftReset(ticks_late);

      QueueCommandSecondResponse(Command::Reset, RESET_TICKS);
      EndCommand();
      return;
    }
    break;

    case Command::MotorOn:
    {
      if (m_secondary_status.motor_on)
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_INCORRECT_NUMBER_OF_PARAMETERS);
      }
      else
      {
        SendACKAndStat();

        // still pending?
        if (m_command_second_response != Command::MotorOn)
        {
          if (CanReadMedia())
            StartMotor();

          QueueCommandSecondResponse(Command::MotorOn, MOTOR_ON_RESPONSE_TICKS);
        }
      }

      EndCommand();
      return;
    }
    break;

    case Command::Mute:
    {
      m_muted = true;
      SendACKAndStat();
      EndCommand();
    }
    break;

    case Command::Demute:
    {
      m_muted = false;
      SendACKAndStat();
      EndCommand();
    }
    break;

    case Command::GetlocL:
    {
      if (!m_last_sector_header_valid)
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      else
      {
        UpdatePhysicalPosition(true);

        m_response_fifo.PushRange(reinterpret_cast<const uint8_t*>(&m_last_sector_header), sizeof(m_last_sector_header));
        m_response_fifo.PushRange(reinterpret_cast<const uint8_t*>(&m_last_sector_subheader),
                                  sizeof(m_last_sector_subheader));
        SetInterrupt(Interrupt::ACK);
      }

      EndCommand();
      return;
    }

    case Command::GetlocP:
    {
      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else
      {
        if (IsSeeking())
          UpdatePositionWhileSeeking();
        else
          UpdatePhysicalPosition(false);

        PushResponse(&m_response_fifo, m_last_subq.track_number_bcd);
        PushResponse(&m_response_fifo, m_last_subq.index_number_bcd);
        PushResponse(&m_response_fifo, m_last_subq.relative_minute_bcd);
        PushResponse(&m_response_fifo, m_last_subq.relative_second_bcd);
        PushResponse(&m_response_fifo, m_last_subq.relative_frame_bcd);
        PushResponse(&m_response_fifo, m_last_subq.absolute_minute_bcd);
        PushResponse(&m_response_fifo, m_last_subq.absolute_second_bcd);
        PushResponse(&m_response_fifo, m_last_subq.absolute_frame_bcd);
        SetInterrupt(Interrupt::ACK);
      }

      EndCommand();
      return;
    }

    case Command::GetTN:
    {
      if (CanReadMedia())
      {
        PushResponse(&m_response_fifo, m_secondary_status.bits);
        PushResponse(&m_response_fifo, BinaryToBCD(static_cast<uint8_t>(CD_IMAGE_FIRST_TRACK_NUMBER(m_reader.GetMedia()))));
        PushResponse(&m_response_fifo, BinaryToBCD(static_cast<uint8_t>(CD_IMAGE_LAST_TRACK_NUMBER(m_reader.GetMedia()))));
        SetInterrupt(Interrupt::ACK);
      }
      else
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }

      EndCommand();
    }
    break;

    case Command::GetTD:
    {
      const uint8_t track = PackedBCDToBinary(m_param_fifo.Peek());

      if (!CanReadMedia())
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_NOT_READY);
      }
      else if (track > m_reader.GetMedia()->num_tracks)
      {
        SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_ARGUMENT);
      }
      else
      {
        cd_position_t pos;
        if (track == 0)
          pos = cd_position_from_lba(m_reader.GetMedia()->lba_count);
        else
          pos = cd_position_from_lba(CD_IMAGE_TRACK(m_reader.GetMedia(), track)->start_lba);

        PushResponse(&m_response_fifo, m_secondary_status.bits);
        PushResponse(&m_response_fifo, BinaryToBCD(static_cast<uint8_t>(pos.minute)));
        PushResponse(&m_response_fifo, BinaryToBCD(static_cast<uint8_t>(pos.second)));

        SetInterrupt(Interrupt::ACK);
      }

      EndCommand();
    }
    break;

    case Command::Getparam:
    {
      PushResponse(&m_response_fifo, m_secondary_status.bits);
      PushResponse(&m_response_fifo, m_mode.bits);
      PushResponse(&m_response_fifo, 0);
      PushResponse(&m_response_fifo, m_xa_filter_file_number);
      PushResponse(&m_response_fifo, m_xa_filter_channel_number);
      SetInterrupt(Interrupt::ACK);
      EndCommand();
    }
    break;

    case Command::Sync:
    {

      SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_COMMAND);
      EndCommand();
    }
    break;

    case Command::VideoCD:
    {
      SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_COMMAND);

      // According to nocash this doesn't clear the parameter FIFO.
      m_command = Command::None;
      timing_event_deactivate(&m_command_event);
      UpdateStatusRegister();
    }
    break;

    default:
    {
      SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_COMMAND);
      EndCommand();
    }
    break;
  }
}

void CDROM::ExecuteTestCommand(uint8_t subcommand)
{
  switch (subcommand)
  {
    case 0x04: // Reset SCEx counters
    {
      m_secondary_status.motor_on = true;
      PushResponse(&m_response_fifo, m_secondary_status.bits);
      SetInterrupt(Interrupt::ACK);
      EndCommand();
      return;
    }

    case 0x05: // Read SCEx counters
    {
      PushResponse(&m_response_fifo, m_secondary_status.bits);
      PushResponse(&m_response_fifo, 0); // # of TOC reads?
      PushResponse(&m_response_fifo, 0); // # of SCEx strings received
      SetInterrupt(Interrupt::ACK);
      EndCommand();
      return;
    }

    case 0x20: // Get CDROM BIOS Date/Version
    {

      static constexpr uint8_t response[] = {0x95, 0x05, 0x16, 0xC1};
      m_response_fifo.PushRange(response, countof(response));
      SetInterrupt(Interrupt::ACK);
      EndCommand();
      return;
    }

    case 0x22:
    {

      switch (System::GetRegion())
      {
        case ConsoleRegion::NTSC_J:
        {
          static constexpr uint8_t response[] = {'f', 'o', 'r', ' ', 'J', 'a', 'p', 'a', 'n'};
          m_response_fifo.PushRange(response, countof(response));
        }
        break;

        case ConsoleRegion::PAL:
        {
          static constexpr uint8_t response[] = {'f', 'o', 'r', ' ', 'E', 'u', 'r', 'o', 'p', 'e'};
          m_response_fifo.PushRange(response, countof(response));
        }
        break;

        case ConsoleRegion::NTSC_U:
        default:
        {
          static constexpr uint8_t response[] = {'f', 'o', 'r', ' ', 'U', '/', 'C'};
          m_response_fifo.PushRange(response, countof(response));
        }
        break;
      }

      SetInterrupt(Interrupt::ACK);
      EndCommand();
      return;
    }

    default:
    {
      SendErrorResponse(STAT_ERROR, ERROR_REASON_INVALID_COMMAND);
      EndCommand();
      return;
    }
  }
}

void CDROM::ExecuteCommandSecondResponse(TickCount ticks_late)
{
  switch (m_command_second_response)
  {
    case Command::GetID:
      DoIDRead();
      break;

    case Command::ReadTOC:
    case Command::Pause:
    case Command::Reset:
    case Command::MotorOn:
    case Command::Stop:
      DoStatSecondResponse();
      break;

    default:
      // The other commands either don't have a second-response phase or
      // shouldn't reach here (they're cleared via ClearCommandSecondResponse
      // before this fires). Listed implicitly to silence the -Wswitch
      // "27 enumeration values not handled" warning Apple Clang produces.
      break;
  }

  m_command_second_response = Command::None;
  timing_event_deactivate(&m_command_second_response_event);
}

void CDROM::QueueCommandSecondResponse(Command command, TickCount ticks)
{
  ClearCommandSecondResponse();
  m_command_second_response = command;
  timing_event_schedule(&m_command_second_response_event, ticks);
}

void CDROM::ClearCommandSecondResponse()
{
  timing_event_deactivate(&m_command_second_response_event);
  m_command_second_response = Command::None;
}

void CDROM::UpdateCommandEvent()
{
  // if there's a pending interrupt, we can't execute the command yet
  // so deactivate it until the interrupt is acknowledged
  if (!HasPendingCommand() || HasPendingInterrupt())
  {
    timing_event_deactivate(&m_command_event);
    return;
  }
  else if (HasPendingCommand())
  {
    timing_event_activate(&m_command_event);
  }
}

void CDROM::ExecuteDrive(TickCount ticks_late)
{
  switch (m_drive_state)
  {
    case DriveState::ShellOpening:
      DoShellOpenComplete(ticks_late);
      break;

    case DriveState::SeekingPhysical:
    case DriveState::SeekingLogical:
      DoSeekComplete(ticks_late);
      break;

    case DriveState::SeekingImplicit:
      CompleteSeek();
      break;

    case DriveState::Reading:
    case DriveState::Playing:
      DoSectorRead();
      break;

    case DriveState::ChangingSession:
      DoChangeSessionComplete();
      break;

    case DriveState::SpinningUp:
      DoSpinUpComplete();
      break;

    case DriveState::ChangingSpeedOrTOCRead:
      DoSpeedChangeOrImplicitTOCReadComplete();
      break;

      // old states, no longer used, but kept for save state compatibility
    case DriveState::UNUSED_ReadingID:
    {
      ClearDriveState();
      DoIDRead();
    }
    break;

    case DriveState::UNUSED_Resetting:
    case DriveState::UNUSED_ReadingTOC:
    {
      ClearDriveState();
      DoStatSecondResponse();
    }
    break;

    case DriveState::UNUSED_Pausing:
    {
      ClearDriveState();
      m_secondary_status.ClearActiveBits();
      DoStatSecondResponse();
    }
    break;

    case DriveState::UNUSED_Stopping:
    {
      ClearDriveState();
      StopMotor();
      DoStatSecondResponse();
    }
    break;

    case DriveState::Idle:
    default:
      break;
  }
}

void CDROM::ClearDriveState()
{
  m_drive_state = DriveState::Idle;
  timing_event_deactivate(&m_drive_event);
}

void CDROM::BeginReading(TickCount ticks_late /* = 0 */, bool after_seek /* = false */)
{
  ClearSectorBuffers();

  if (!after_seek && m_setloc_pending)
  {
    BeginSeeking(true, true, false);
    return;
  }

  // If we were seeking, we want to start reading from the seek target, not the current sector
  // Fixes crash in Disney's The Lion King - Simba's Mighty Adventure.
  if (IsSeeking())
  {

    // Implicit seeks won't trigger the read, so swap it for a logical.
    if (m_drive_state == DriveState::SeekingImplicit)
      m_drive_state = DriveState::SeekingLogical;

    m_read_after_seek = true;
    m_play_after_seek = false;
    return;
  }

  const TickCount ticks = GetTicksForRead();
  const TickCount first_sector_ticks = ticks + (after_seek ? 0 : GetTicksForSeek(m_current_lba)) - ticks_late;

  ResetAudioDecoder();

  m_drive_state = DriveState::Reading;
  m_drive_event.interval = ticks;
  timing_event_schedule(&m_drive_event, first_sector_ticks);
  m_current_read_sector_buffer = 0;
  m_current_write_sector_buffer = 0;

  m_requested_lba = m_current_lba;
  m_reader.QueueReadSector(m_requested_lba);
}

void CDROM::BeginPlaying(uint8_t track, TickCount ticks_late /* = 0 */, bool after_seek /* = false */)
{
  m_last_cdda_report_frame_nibble = 0xFF;
  m_play_track_number_bcd = track;
  m_fast_forward_rate = 0;

  // if track zero, start from current position
  if (track != 0)
  {
    // play specific track?
    if (track > m_reader.GetMedia()->num_tracks)
    {
      /* Restart the track the drive is at. The image's own position is ahead of
       * it, maybe in the lead-out, and belongs to the thread that reads. */
      const cd_image_t* media = m_reader.GetMedia();
      track = static_cast<uint8_t>(media->num_tracks);
      while (track > 1 && CD_IMAGE_TRACK(media, track)->start_lba > m_current_lba)
        track--;
    }

    m_setloc_position = cd_position_from_lba(CD_IMAGE_TRACK(m_reader.GetMedia(), track)->start_lba);
    m_setloc_pending = true;
  }

  if (m_setloc_pending)
  {
    BeginSeeking(false, false, true);
    return;
  }

  const TickCount ticks = GetTicksForRead();
  const TickCount first_sector_ticks = ticks + (after_seek ? 0 : GetTicksForSeek(m_current_lba, true)) - ticks_late;

  ClearSectorBuffers();
  ResetAudioDecoder();

  m_drive_state = DriveState::Playing;
  m_drive_event.interval = ticks;
  timing_event_schedule(&m_drive_event, first_sector_ticks);
  m_current_read_sector_buffer = 0;
  m_current_write_sector_buffer = 0;

  m_requested_lba = m_current_lba;
  m_reader.QueueReadSector(m_requested_lba);
}

void CDROM::BeginSeeking(bool logical, bool read_after_seek, bool play_after_seek)
{
  m_read_after_seek = read_after_seek;
  m_play_after_seek = play_after_seek;

  // TODO: Pending should stay set on seek command.
  m_setloc_pending = false;

  const cd_lba_t seek_lba = CD_POSITION_TO_LBA(m_setloc_position);
  const TickCount seek_time = GetTicksForSeek(seek_lba, play_after_seek);

  m_secondary_status.SetSeeking();
  m_last_sector_header_valid = false;
  ResetAudioDecoder();

  m_drive_state = logical ? DriveState::SeekingLogical : DriveState::SeekingPhysical;
  timing_event_set_interval_and_schedule(&m_drive_event, seek_time);

  m_seek_start_lba = m_current_lba;
  m_seek_end_lba = seek_lba;
  m_requested_lba = seek_lba;
  m_reader.QueueReadSector(m_requested_lba);
}

void CDROM::UpdatePositionWhileSeeking()
{
  /* A speed change during the seek leaves more ticks than its interval has. */
  const TickCount interval = std::max(m_drive_event.interval, 1);
  const TickCount remaining = std::clamp(timing_event_ticks_until_next_execution(&m_drive_event), 0, interval);
  const float completed_frac = 1.0f - (static_cast<float>(remaining) / static_cast<float>(interval));

  cd_lba_t current_lba;
  if (m_seek_end_lba > m_seek_start_lba)
  {
    current_lba =
      m_seek_start_lba +
      std::max<cd_lba_t>(
        static_cast<cd_lba_t>(static_cast<float>(m_seek_end_lba - m_seek_start_lba) * completed_frac), 1);
  }
  else if (m_seek_end_lba < m_seek_start_lba)
  {
    current_lba =
      m_seek_start_lba -
      std::max<cd_lba_t>(
        static_cast<cd_lba_t>(static_cast<float>(m_seek_start_lba - m_seek_end_lba) * completed_frac), 1);
  }
  else
  {
    // strange seek...
    return;
  }

  // access the image directly since we want to preserve the cached data for the seek complete
  cd_subchannel_q_t subq;
  if (   m_reader.ReadSectorUncached(current_lba, &subq, nullptr)
      && CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
    m_last_subq = subq;

  m_current_lba = current_lba;
  m_physical_lba = current_lba;
  m_physical_lba_update_tick = timing_events_global_tick_counter();
  m_physical_lba_update_carry = 0;
}

void CDROM::UpdatePhysicalPosition(bool update_logical)
{
  const uint32_t ticks = timing_events_global_tick_counter();
  if (IsSeeking() || IsReadingOrPlaying() || !m_secondary_status.motor_on)
  {
    // If we're seeking+reading the first sector (no stat bits set), we need to return the set/current lba, not the last
    // physical LBA. Failing to do so may result in a track-jumped position getting returned in GetlocP, which causes
    // Mad Panic Coaster to go into a seek+play loop.
    if ((m_secondary_status.bits & (STAT_READING | STAT_PLAYING_CDDA | STAT_MOTOR_ON)) == STAT_MOTOR_ON &&
        m_current_lba != m_physical_lba)
      SetHoldPosition(m_current_lba, true);

    // Otherwise, this gets updated by the read event.
    return;
  }

  const uint32_t ticks_per_read = GetTicksForRead();
  const uint32_t diff = ticks - m_physical_lba_update_tick + m_physical_lba_update_carry;
  const uint32_t sector_diff = diff / ticks_per_read;
  const uint32_t carry = diff % ticks_per_read;
  if (sector_diff > 0)
  {
    cd_lba_t hold_offset;
    cd_lba_t sectors_per_track;

    // hardware tests show that it holds much closer to the target sector in logical mode
    if (m_last_sector_header_valid)
    {
      hold_offset = 2;
      sectors_per_track = 4;
    }
    else
    {
      hold_offset = 0;
      sectors_per_track =
        static_cast<cd_lba_t>(7.0f + 2.811844405f * std::log(static_cast<float>(m_current_lba / 4500u) + 1u));
    }

    const cd_lba_t hold_position = m_current_lba + hold_offset;
    const cd_lba_t base =
      (hold_position >= (sectors_per_track - 1)) ? (hold_position - (sectors_per_track - 1)) : hold_position;
    if (m_physical_lba < base)
      m_physical_lba = base;

    const cd_lba_t old_offset = m_physical_lba - base;
    const cd_lba_t new_offset = (old_offset + sector_diff) % sectors_per_track;
    const cd_lba_t new_physical_lba = base + new_offset;
    if (m_physical_lba != new_physical_lba)
    {
      m_physical_lba = new_physical_lba;

      cd_subchannel_q_t subq;
      CDROMAsyncReader::SectorBuffer raw_sector;
      if (m_reader.ReadSectorUncached(new_physical_lba, &subq, update_logical ? &raw_sector : nullptr))
      {
        if (CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
          m_last_subq = subq;

        if (update_logical)
          ProcessDataSectorHeader(raw_sector.data());
      }

      m_physical_lba_update_tick = ticks;
      m_physical_lba_update_carry = carry;
    }
  }
}

void CDROM::SetHoldPosition(cd_lba_t lba, bool update_subq)
{
  if (update_subq && m_physical_lba != lba && CanReadMedia())
  {
    cd_subchannel_q_t subq;
    if (   m_reader.ReadSectorUncached(lba, &subq, nullptr)
        && CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
      m_last_subq = subq;
  }

  m_current_lba = lba;
  m_physical_lba = lba;
  m_physical_lba_update_tick = timing_events_global_tick_counter();
  m_physical_lba_update_carry = 0;
}

void CDROM::DoShellOpenComplete(TickCount ticks_late)
{
  // media is now readable (if any)
  ClearDriveState();

  if (CanReadMedia())
    StartMotor();
}

bool CDROM::CompleteSeek()
{
  const bool logical = (m_drive_state == DriveState::SeekingLogical);
  ClearDriveState();

  bool seek_okay = m_reader.WaitForReadToComplete();
  if (seek_okay)
  {
    const cd_subchannel_q_t& subq = m_reader.GetSectorSubQ();
    if (CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
    {
      // seek and update sub-q for ReadP command
      m_last_subq = subq;
      /* The CRC was checked on the way in: the sector found has to be the one sought. */
      const cd_position_t seek_pos = cd_position_from_lba(m_reader.GetLastReadSector());
      const uint8_t seek_mm = CD_BINARY_TO_BCD(seek_pos.minute);
      const uint8_t seek_ss = CD_BINARY_TO_BCD(seek_pos.second);
      const uint8_t seek_ff = CD_BINARY_TO_BCD(seek_pos.frame);
      seek_okay = (subq.absolute_minute_bcd == seek_mm && subq.absolute_second_bcd == seek_ss &&
                   subq.absolute_frame_bcd == seek_ff);
      if (seek_okay)
      {
        if (((subq.control_bits & CD_Q_CONTROL_DATA) != 0))
        {
          if (logical)
          {
            ProcessDataSectorHeader(m_reader.GetSectorBuffer().data());
            seek_okay = (m_last_sector_header.minute == seek_mm && m_last_sector_header.second == seek_ss &&
                         m_last_sector_header.frame == seek_ff);
          }
        }
        else
        {
          if (logical)
          {
            // If CDDA mode isn't enabled and we're reading an audio sector, we need to fail the seek.
            // Test cases:
            //  - Wizard's Harmony does a logical seek to an audio sector, and expects it to succeed.
            //  - Vib-ribbon starts a read at an audio sector, and expects it to fail.
            if (m_read_after_seek)
              seek_okay = m_mode.cdda;
          }
        }

        if (subq.track_number_bcd == CD_LEAD_OUT_TRACK_NUMBER)
          seek_okay = false;
      }
    }

    m_current_lba = m_reader.GetLastReadSector();
  }

  m_physical_lba = m_current_lba;
  m_physical_lba_update_tick = timing_events_global_tick_counter();
  m_physical_lba_update_carry = 0;
  return seek_okay;
}

void CDROM::DoSeekComplete(TickCount ticks_late)
{
#if 0
  const bool logical = (m_drive_state == DriveState::SeekingLogical);
#endif
  const bool seek_okay = CompleteSeek();
  if (seek_okay)
  {
    // seek complete, transition to play/read if requested
    // INT2 is not sent on play/read
    if (m_read_after_seek)
    {
      BeginReading(ticks_late, true);
    }
    else if (m_play_after_seek)
    {
      BeginPlaying(0, ticks_late, true);
    }
    else
    {
      m_secondary_status.ClearActiveBits();
      PushResponse(&m_async_response_fifo, m_secondary_status.bits);
      SetAsyncInterrupt(Interrupt::Complete);
    }
  }
  else
  {
    m_secondary_status.ClearActiveBits();
    SendAsyncErrorResponse(STAT_SEEK_ERROR, 0x04);
    m_last_sector_header_valid = false;
  }

  m_setloc_pending = false;
  m_read_after_seek = false;
  m_play_after_seek = false;
  UpdateStatusRegister();
}

void CDROM::DoStatSecondResponse()
{
  // Mainly for Reset/MotorOn.
  if (!CanReadMedia())
  {
    SendAsyncErrorResponse(STAT_ERROR, 0x08);
    return;
  }

  m_async_response_fifo.Clear();
  PushResponse(&m_async_response_fifo, m_secondary_status.bits);
  SetAsyncInterrupt(Interrupt::Complete);
}

void CDROM::DoChangeSessionComplete()
{
  ClearDriveState();
  m_secondary_status.ClearActiveBits();
  m_secondary_status.motor_on = true;

  m_async_response_fifo.Clear();
  if (m_async_command_parameter == 0x01)
  {
    PushResponse(&m_async_response_fifo, m_secondary_status.bits);
    SetAsyncInterrupt(Interrupt::Complete);
  }
  else
  {
    // we don't emulate multisession discs.. for now
    SendAsyncErrorResponse(STAT_SEEK_ERROR, 0x40);
  }
}

void CDROM::DoSpinUpComplete()
{
  m_drive_state = DriveState::Idle;
  timing_event_deactivate(&m_drive_event);
  m_secondary_status.ClearActiveBits();
  m_secondary_status.motor_on = true;
}

void CDROM::DoSpeedChangeOrImplicitTOCReadComplete()
{
  m_drive_state = DriveState::Idle;
  timing_event_deactivate(&m_drive_event);
}

void CDROM::DoIDRead()
{
  m_secondary_status.ClearActiveBits();
  m_secondary_status.motor_on = CanReadMedia();

  // TODO: Audio CD.
  uint8_t stat_byte = m_secondary_status.bits;
  uint8_t flags_byte = 0;
  if (!CanReadMedia())
  {
    stat_byte |= STAT_ID_ERROR;
    flags_byte |= (1 << 6); // Disc Missing
  }
  else
  {
    if (!IsMediaPS1Disc())
    {
      stat_byte |= STAT_ID_ERROR;
      flags_byte |= (1 << 7) | (1 << 4); // Unlicensed + Audio CD
    }
    else if (!DoesMediaRegionMatchConsole())
    {
      stat_byte |= STAT_ID_ERROR;
      flags_byte |= (1 << 7); // Unlicensed
    }
  }

  m_async_response_fifo.Clear();
  PushResponse(&m_async_response_fifo, stat_byte);
  PushResponse(&m_async_response_fifo, flags_byte);
  PushResponse(&m_async_response_fifo, 0x20); // TODO: Disc type from TOC
  PushResponse(&m_async_response_fifo, 0x00); // TODO: Session info?

  static constexpr uint32_t REGION_STRING_LENGTH = 4;
  static constexpr std::array<std::array<uint8_t, REGION_STRING_LENGTH>, static_cast<size_t>(DiscRegion::Count)>
    region_strings = {{{'S', 'C', 'E', 'I'}, {'S', 'C', 'E', 'A'}, {'S', 'C', 'E', 'E'}, {0, 0, 0, 0}}};
  m_async_response_fifo.PushRange(region_strings[static_cast<uint8_t>(m_disc_region)].data(), REGION_STRING_LENGTH);

  SetAsyncInterrupt((flags_byte != 0) ? Interrupt::Error : Interrupt::Complete);
}

void CDROM::StopReadingWithDataEnd()
{
  ClearAsyncInterrupt();
  PushResponse(&m_async_response_fifo, m_secondary_status.bits);
  SetAsyncInterrupt(Interrupt::DataEnd);

  m_secondary_status.ClearActiveBits();
  ClearDriveState();
}

void CDROM::StartMotor()
{
  if (m_drive_state == DriveState::SpinningUp)
    return;

  m_drive_state = DriveState::SpinningUp;
  timing_event_schedule(&m_drive_event, GetTicksForSpinUp());
}

void CDROM::StopMotor()
{
  m_secondary_status.ClearActiveBits();
  m_secondary_status.motor_on = false;
  ClearDriveState();
  SetHoldPosition(0, false);
  m_last_sector_header_valid = false; // TODO: correct?
}

void CDROM::DoSectorRead()
{
  // TODO: Queue the next read here and swap the buffer.
  // TODO: Error handling
  if (!m_reader.WaitForReadToComplete()) { }

  m_current_lba = m_reader.GetLastReadSector();
  m_physical_lba = m_current_lba;
  m_physical_lba_update_tick = timing_events_global_tick_counter();
  m_physical_lba_update_carry = 0;

  m_secondary_status.SetReadingBits(m_drive_state == DriveState::Playing);

  const cd_subchannel_q_t& subq = m_reader.GetSectorSubQ();
  const bool subq_valid = CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq);
  if (subq_valid)
    m_last_subq = subq;

  if (subq.track_number_bcd == CD_LEAD_OUT_TRACK_NUMBER)
  {
    StopReadingWithDataEnd();
    StopMotor();
    return;
  }

  const bool is_data_sector = ((subq.control_bits & CD_Q_CONTROL_DATA) != 0);
  if (!is_data_sector)
  {
    // track number was not specified, but we've found the track now
    if (m_play_track_number_bcd == 0)
      m_play_track_number_bcd = subq.track_number_bcd;
    else if (m_mode.auto_pause && subq.track_number_bcd != m_play_track_number_bcd)
    {
      // we don't want to update the position if the track changes, so we check it before reading the actual sector.
      StopReadingWithDataEnd();
      return;
    }
  }
  else
  {
    ProcessDataSectorHeader(m_reader.GetSectorBuffer().data());
  }

  uint32_t next_sector = m_current_lba + 1u;
  if (is_data_sector && m_drive_state == DriveState::Reading)
  {
    ProcessDataSector(m_reader.GetSectorBuffer().data(), subq);
  }
  else if (!is_data_sector &&
           (m_drive_state == DriveState::Playing || (m_drive_state == DriveState::Reading && m_mode.cdda)))
  {
    ProcessCDDASector(m_reader.GetSectorBuffer().data(), subq);

    if (m_fast_forward_rate != 0)
      next_sector = m_current_lba + static_cast<uint32_t>(static_cast<int8_t>(m_fast_forward_rate));
  }

  m_requested_lba = next_sector;
  m_reader.QueueReadSector(m_requested_lba);
}

void CDROM::ProcessDataSectorHeader(const uint8_t* raw_sector)
{
  std::memcpy(&m_last_sector_header, &raw_sector[SECTOR_SYNC_SIZE], sizeof(m_last_sector_header));
  std::memcpy(&m_last_sector_subheader, &raw_sector[SECTOR_SYNC_SIZE + sizeof(m_last_sector_header)],
              sizeof(m_last_sector_subheader));
  m_last_sector_header_valid = true;
}

void CDROM::ProcessDataSector(const uint8_t* raw_sector, const cd_subchannel_q_t& subq)
{
  const uint32_t sb_num = (m_current_write_sector_buffer + 1) % NUM_SECTOR_BUFFERS;

  if (m_mode.xa_enable && m_last_sector_header.sector_mode == 2)
  {
    if ((m_last_sector_subheader.submode & (XA_SUBMODE_REALTIME | XA_SUBMODE_AUDIO)) ==
        (XA_SUBMODE_REALTIME | XA_SUBMODE_AUDIO))
    {
      ProcessXAADPCMSector(raw_sector, subq);

      // Audio+realtime sectors aren't delivered to the CPU.
      return;
    }
  }

  // TODO: How does XA relate to this buffering?
  SectorBuffer* sb = &m_sector_buffers[sb_num];

  if (m_mode.read_raw_sector)
  {
    std::memcpy(sb->data.data(), raw_sector + SECTOR_SYNC_SIZE, RAW_SECTOR_OUTPUT_SIZE);
    sb->size = RAW_SECTOR_OUTPUT_SIZE;
  }
  else
  {
    // TODO: This should actually depend on the mode...
    if (m_last_sector_header.sector_mode != 2)
      return;

    std::memcpy(sb->data.data(), raw_sector + CD_SECTOR_SYNC_SIZE + 12, DATA_SECTOR_OUTPUT_SIZE);
    sb->size = DATA_SECTOR_OUTPUT_SIZE;
  }

  m_current_write_sector_buffer = sb_num;

  // Deliver to CPU
  if (HasPendingAsyncInterrupt())
    ClearAsyncInterrupt();

  PushResponse(&m_async_response_fifo, m_secondary_status.bits);
  SetAsyncInterrupt(Interrupt::DataReady);
}

static std::array<std::array<int16_t, 29>, 7> s_zigzag_table = {
  {{0,      0x0,     0x0,     0x0,    0x0,     -0x0002, 0x000A,  -0x0022, 0x0041, -0x0054,
    0x0034, 0x0009,  -0x010A, 0x0400, -0x0A78, 0x234C,  0x6794,  -0x1780, 0x0BCD, -0x0623,
    0x0350, -0x016D, 0x006B,  0x000A, -0x0010, 0x0011,  -0x0008, 0x0003,  -0x0001},
   {0,       0x0,    0x0,     -0x0002, 0x0,    0x0003,  -0x0013, 0x003C,  -0x004B, 0x00A2,
    -0x00E3, 0x0132, -0x0043, -0x0267, 0x0C9D, 0x74BB,  -0x11B4, 0x09B8,  -0x05BF, 0x0372,
    -0x01A8, 0x00A6, -0x001B, 0x0005,  0x0006, -0x0008, 0x0003,  -0x0001, 0x0},
   {0,      0x0,     -0x0001, 0x0003,  -0x0002, -0x0005, 0x001F,  -0x004A, 0x00B3, -0x0192,
    0x02B1, -0x039E, 0x04F8,  -0x05A6, 0x7939,  -0x05A6, 0x04F8,  -0x039E, 0x02B1, -0x0192,
    0x00B3, -0x004A, 0x001F,  -0x0005, -0x0002, 0x0003,  -0x0001, 0x0,     0x0},
   {0,       -0x0001, 0x0003,  -0x0008, 0x0006, 0x0005,  -0x001B, 0x00A6, -0x01A8, 0x0372,
    -0x05BF, 0x09B8,  -0x11B4, 0x74BB,  0x0C9D, -0x0267, -0x0043, 0x0132, -0x00E3, 0x00A2,
    -0x004B, 0x003C,  -0x0013, 0x0003,  0x0,    -0x0002, 0x0,     0x0,    0x0},
   {-0x0001, 0x0003,  -0x0008, 0x0011,  -0x0010, 0x000A, 0x006B,  -0x016D, 0x0350, -0x0623,
    0x0BCD,  -0x1780, 0x6794,  0x234C,  -0x0A78, 0x0400, -0x010A, 0x0009,  0x0034, -0x0054,
    0x0041,  -0x0022, 0x000A,  -0x0001, 0x0,     0x0001, 0x0,     0x0,     0x0},
   {0x0002,  -0x0008, 0x0010,  -0x0023, 0x002B, 0x001A,  -0x00EB, 0x027B,  -0x0548, 0x0AFA,
    -0x16FA, 0x53E0,  0x3C07,  -0x1249, 0x080E, -0x0347, 0x015B,  -0x0044, -0x0017, 0x0046,
    -0x0023, 0x0011,  -0x0005, 0x0,     0x0,    0x0,     0x0,     0x0,     0x0},
   {-0x0005, 0x0011,  -0x0023, 0x0046, -0x0017, -0x0044, 0x015B,  -0x0347, 0x080E, -0x1249,
    0x3C07,  0x53E0,  -0x16FA, 0x0AFA, -0x0548, 0x027B,  -0x00EB, 0x001A,  0x002B, -0x0023,
    0x0010,  -0x0008, 0x0002,  0x0,    0x0,     0x0,     0x0,     0x0,     0x0}}};

static int16_t ZigZagInterpolate(const int16_t* ringbuf, const int16_t* table, uint8_t p)
{
  int32_t sum = 0;
  for (uint8_t i = 0; i < 29; i++)
    sum += (int32_t(ringbuf[(p - i) & 0x1F]) * int32_t(table[i])) / 0x8000;

  return static_cast<int16_t>(std::clamp<int32_t>(sum, -0x8000, 0x7FFF));
}

template<bool STEREO, bool SAMPLE_RATE>
void CDROM::ResampleXAADPCM(const int16_t* frames_in, uint32_t num_frames_in)
{
  // Since the disc reads and SPU are running at different speeds, we might be _slightly_ behind, which is fine, since
  // the SPU will over-read in the next batch to catch up.
  if (m_audio_fifo.GetSize() > AUDIO_FIFO_LOW_WATERMARK)
    return;

  int16_t* left_ringbuf = m_xa_resample_ring_buffer[0].data();
  int16_t* right_ringbuf = m_xa_resample_ring_buffer[1].data();
  uint8_t p = m_xa_resample_p;
  uint8_t sixstep = m_xa_resample_sixstep;
  for (uint32_t in_sample_index = 0; in_sample_index < num_frames_in; in_sample_index++)
  {
    const int16_t left = *(frames_in++);
    const int16_t right = STEREO ? *(frames_in++) : left;

    if constexpr (!STEREO)
    {
      (void)right;
    }

    for (uint32_t sample_dup = 0; sample_dup < (SAMPLE_RATE ? 2 : 1); sample_dup++)
    {
      left_ringbuf[p] = left;
      if constexpr (STEREO)
        right_ringbuf[p] = right;
      p = (p + 1) % 32;
      sixstep--;

      if (sixstep == 0)
      {
        sixstep = 6;
        for (uint32_t j = 0; j < 7; j++)
        {
          const int16_t left_interp = ZigZagInterpolate(left_ringbuf, s_zigzag_table[j].data(), p);
          const int16_t right_interp = STEREO ? ZigZagInterpolate(right_ringbuf, s_zigzag_table[j].data(), p) : left_interp;
          AddCDAudioFrame(left_interp, right_interp);
        }
      }
    }
  }

  m_xa_resample_p = p;
  m_xa_resample_sixstep = sixstep;
}

void CDROM::ResetCurrentXAFile()
{
  m_xa_current_channel_number = 0;
  m_xa_current_file_number = 0;
  m_xa_current_set = false;
}

void CDROM::ResetAudioDecoder()
{
  ResetCurrentXAFile();

  m_xa_last_samples.fill(0);
  for (uint32_t i = 0; i < 2; i++)
  {
    m_xa_resample_ring_buffer[i].fill(0);
    m_xa_resample_p = 0;
    m_xa_resample_sixstep = 6;
  }
  m_audio_fifo.Clear();
}

void CDROM::ProcessXAADPCMSector(const uint8_t* raw_sector, const cd_subchannel_q_t& subq)
{
  // Check for automatic ADPCM filter.
  if (m_mode.xa_filter && (m_last_sector_subheader.file_number != m_xa_filter_file_number ||
                           m_last_sector_subheader.channel_number != m_xa_filter_channel_number))
    return;

  // Track the current file being played. If this is not set by the filter, it'll be set by the first file/sector which
  // is read. Fixes audio in Tomb Raider III menu.
  if (!m_xa_current_set)
  {
    // Some games (Taxi 2 and Blues Blues) have junk audio sectors with a channel number of 255.
    // We need to skip them otherwise it ends up playing the incorrect file.
    // TODO: Verify with a hardware test.
    if (m_last_sector_subheader.channel_number == 255 && (!m_mode.xa_filter || m_xa_filter_channel_number != 255))
      return;

    m_xa_current_file_number = m_last_sector_subheader.file_number;
    m_xa_current_channel_number = m_last_sector_subheader.channel_number;
    m_xa_current_set = true;
  }
  else if (m_last_sector_subheader.file_number != m_xa_current_file_number ||
           m_last_sector_subheader.channel_number != m_xa_current_channel_number)
    return;

  // Reset current file on EOF, and play the file in the next sector.
  if (m_last_sector_subheader.submode & XA_SUBMODE_EOF)
    ResetCurrentXAFile();

  std::array<int16_t, XA_ADPCM_SAMPLES_PER_SECTOR_4BIT> sample_buffer;
  cd_xa_decode_adpcm_sector(raw_sector, sample_buffer.data(), m_xa_last_samples.data());

  // Only send to SPU if we're not muted.
  if (m_muted || m_adpcm_muted || g_settings.cdrom_mute_cd_audio)
    return;

  spu_generate_pending_samples();

  if (XA_CODING_IS_STEREO(m_last_sector_subheader.codinginfo))
  {
    const uint32_t num_samples = XA_CODING_SAMPLES_PER_SECTOR(m_last_sector_subheader.codinginfo) / 2;
    if (XA_CODING_IS_HALF_SAMPLE_RATE(m_last_sector_subheader.codinginfo))
      ResampleXAADPCM<true, true>(sample_buffer.data(), num_samples);
    else
      ResampleXAADPCM<true, false>(sample_buffer.data(), num_samples);
  }
  else
  {
    const uint32_t num_samples = XA_CODING_SAMPLES_PER_SECTOR(m_last_sector_subheader.codinginfo);
    if (XA_CODING_IS_HALF_SAMPLE_RATE(m_last_sector_subheader.codinginfo))
      ResampleXAADPCM<false, true>(sample_buffer.data(), num_samples);
    else
      ResampleXAADPCM<false, false>(sample_buffer.data(), num_samples);
  }
}

static int16_t GetPeakVolume(const uint8_t* raw_sector, uint8_t channel)
{
  static constexpr uint32_t NUM_SAMPLES = CD_RAW_SECTOR_SIZE / sizeof(int16_t);

#if defined(CPU_X64)
  const uint8_t* current_ptr = raw_sector;
  __m128i v_peak = _mm_set1_epi16(0);
  for (uint32_t i = 0; i < NUM_SAMPLES; i += 8)
  {
    __m128i val = _mm_loadu_si128(reinterpret_cast<const __m128i*>(current_ptr));
    v_peak = _mm_max_epi16(val, v_peak);
    current_ptr += 16;
  }
  int16_t v_peaks[8];
  _mm_store_si128(reinterpret_cast<__m128i*>(v_peaks), v_peak);
  if (channel == 0)
    return std::max(v_peaks[0], std::max(v_peaks[2], std::max(v_peaks[4], v_peaks[6])));
  else
    return std::max(v_peaks[1], std::max(v_peaks[3], std::max(v_peaks[5], v_peaks[7])));
#else
  const uint8_t* current_ptr = raw_sector + (channel * sizeof(int16_t));
  int16_t peak = 0;

  for (uint32_t i = 0; i < NUM_SAMPLES; i += 2)
  {
    int16_t sample;
    std::memcpy(&sample, current_ptr, sizeof(sample));
    peak = std::max(peak, sample);
    current_ptr += sizeof(int16_t) * 2;
  }

  return peak;
#endif
}

void CDROM::ProcessCDDASector(const uint8_t* raw_sector, const cd_subchannel_q_t& subq)
{
  // For CDDA sectors, the whole sector contains the audio data.

  // The reporting doesn't happen if we're reading with the CDDA mode bit set.
  if (m_drive_state == DriveState::Playing && m_mode.report_audio)
  {
    const uint8_t frame_nibble = subq.absolute_frame_bcd >> 4;

    if (m_last_cdda_report_frame_nibble != frame_nibble)
    {
      m_last_cdda_report_frame_nibble = frame_nibble;

      ClearAsyncInterrupt();
      PushResponse(&m_async_response_fifo, m_secondary_status.bits);
      PushResponse(&m_async_response_fifo, subq.track_number_bcd);
      PushResponse(&m_async_response_fifo, subq.index_number_bcd);
      if (subq.absolute_frame_bcd & 0x10)
      {
        PushResponse(&m_async_response_fifo, subq.relative_minute_bcd);
        PushResponse(&m_async_response_fifo, 0x80 | subq.relative_second_bcd);
        PushResponse(&m_async_response_fifo, subq.relative_frame_bcd);
      }
      else
      {
        PushResponse(&m_async_response_fifo, subq.absolute_minute_bcd);
        PushResponse(&m_async_response_fifo, subq.absolute_second_bcd);
        PushResponse(&m_async_response_fifo, subq.absolute_frame_bcd);
      }

      const uint8_t channel = subq.absolute_second_bcd & 1u;
      const int16_t peak_volume = std::min<int16_t>(GetPeakVolume(raw_sector, channel), 32767);
      const uint16_t peak_value = (static_cast<uint16_t>(channel) << 15) | peak_volume;

      PushResponse(&m_async_response_fifo, static_cast<uint8_t>(peak_value));      // peak low
      PushResponse(&m_async_response_fifo, static_cast<uint8_t>(peak_value >> 8)); // peak high
      SetAsyncInterrupt(Interrupt::DataReady);
    }
  }

  // Apply volume when pushing sectors to SPU.
  if (m_muted || g_settings.cdrom_mute_cd_audio)
    return;

  spu_generate_pending_samples();

  constexpr bool is_stereo = true;
  constexpr uint32_t num_samples = CD_RAW_SECTOR_SIZE / sizeof(int16_t) / (is_stereo ? 2 : 1);
  const uint32_t remaining_space = m_audio_fifo.GetSpace();
  if (remaining_space < num_samples)
    m_audio_fifo.Remove(num_samples - remaining_space);

  const uint8_t* sector_ptr = raw_sector;
  for (uint32_t i = 0; i < num_samples; i++)
  {
    int16_t samp_left, samp_right;
    std::memcpy(&samp_left, sector_ptr, sizeof(samp_left));
    std::memcpy(&samp_right, sector_ptr + sizeof(int16_t), sizeof(samp_right));
    sector_ptr += sizeof(int16_t) * 2;
    AddCDAudioFrame(samp_left, samp_right);
  }
}

void CDROM::LoadDataFIFO()
{
  if (!m_data_fifo.IsEmpty())
    return;

  // any data to load?
  SectorBuffer& sb = m_sector_buffers[m_current_read_sector_buffer];
  if (sb.size == 0)
    m_data_fifo.PushRange(sb.data.data(), RAW_SECTOR_OUTPUT_SIZE);
  else
  {
    m_data_fifo.PushRange(sb.data.data(), sb.size);
    sb.size = 0;
  }

  SectorBuffer& next_sb = m_sector_buffers[m_current_write_sector_buffer];
  if (next_sb.size > 0)
  {
    PushResponse(&m_async_response_fifo, m_secondary_status.bits);
    SetAsyncInterrupt(Interrupt::DataReady);
  }
}

void CDROM::ClearSectorBuffers()
{
  for (uint32_t i = 0; i < NUM_SECTOR_BUFFERS; i++)
    m_sector_buffers[i].size = 0;
}
