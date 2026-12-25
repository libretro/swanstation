#include "psf_loader.h"
#include "bios.h"
#include "common/file_system.h"
#include "system.h"
#include <encodings/deflate.h>
#include <cctype>
#include <cstring>

namespace PSFLoader {

std::optional<std::string> File::GetTagString(const char* tag_name) const
{
  TagMap::const_iterator it = m_tags.find(tag_name);
  if (it == m_tags.end())
    return std::nullopt;

  return it->second;
}

std::optional<int> File::GetTagInt(const char* tag_name) const
{
  TagMap::const_iterator it = m_tags.find(tag_name);
  if (it == m_tags.end())
    return std::nullopt;

  return std::atoi(it->second.c_str());
}

std::string File::GetTagString(const char* tag_name, const char* default_value) const
{
  std::optional<std::string> value(GetTagString(tag_name));
  if (value.has_value())
    return value.value();

  return default_value;
}

int File::GetTagInt(const char* tag_name, int default_value) const
{
  return GetTagInt(tag_name).value_or(default_value);
}

bool File::Load(const char* path)
{
  // Parsed where the file is, and returned once the program and its tags
  // have been taken out of it.
  FileSystem::BorrowedFile file;
  if (!FileSystem::BorrowFile(&file, path))
    return false;

  const bool result = (file.size > 0 && file.size <= UINT32_MAX) && Parse(file.data, static_cast<uint32_t>(file.size));
  FileSystem::ReturnFile(&file);
  return result;
}

bool File::Parse(const uint8_t* file_pointer, uint32_t file_size)
{
  const uint8_t* const file_pointer_end = file_pointer + file_size;

  PSFHeader header;
  std::memcpy(&header, file_pointer, sizeof(header));
  file_pointer += sizeof(header);
  if (header.id[0] != 'P' || header.id[1] != 'S' || header.id[2] != 'F' || header.version != 0x01 ||
      header.compressed_program_size == 0 ||
      (sizeof(header) + header.reserved_area_size + header.compressed_program_size) > file_size)
    return false;

  file_pointer += header.reserved_area_size;

  m_program_data.resize(MAX_PROGRAM_SIZE);

  // zlib-wrapped, and done in one pass because the output is the largest a
  // program may be.
  void* const inflater = rinflate_new(15);
  if (!inflater)
    return false;

  size_t program_size = 0;
  rinflate_set_in(inflater, file_pointer, static_cast<size_t>(file_pointer_end - file_pointer));
  rinflate_set_out(inflater, m_program_data.data(), m_program_data.size());
  const int inflate_result = rinflate_process(inflater, nullptr, &program_size);
  rinflate_free(inflater);
  if (inflate_result != RDEFLATE_PROCESS_END)
    return false;

  m_program_data.resize(program_size);
  file_pointer += header.compressed_program_size;

  uint32_t remaining_tag_data = static_cast<uint32_t>(file_pointer_end - file_pointer);
  static constexpr char tag_signature[] = {'[', 'T', 'A', 'G', ']'};
  if (remaining_tag_data >= sizeof(tag_signature) &&
      std::memcmp(file_pointer, tag_signature, sizeof(tag_signature)) == 0)
  {
    file_pointer += sizeof(tag_signature);

    while (file_pointer < file_pointer_end)
    {
      // skip whitespace
      while (file_pointer < file_pointer_end && *file_pointer <= 0x20)
        file_pointer++;

      std::string tag_key;
      while (file_pointer < file_pointer_end && *file_pointer != '=')
        tag_key += (static_cast<char>(*(file_pointer++)));

      // skip =
      if (file_pointer < file_pointer_end)
        file_pointer++;

      std::string tag_value;
      while (file_pointer < file_pointer_end && *file_pointer != '\n')
        tag_value += (static_cast<char>(*(file_pointer++)));

      if (!tag_key.empty())
        m_tags.emplace(std::move(tag_key), std::move(tag_value));
    }
  }

  // Region detection.
  m_region = BIOS::GetPSExeDiscRegion(*reinterpret_cast<const BIOS::PSEXEHeader*>(m_program_data.data()));

  // _refresh tag takes precedence.
  const int refresh_tag = GetTagInt("_region", 0);
  if (refresh_tag == 60)
    m_region = DISC_REGION_NTSC_U;
  else if (refresh_tag == 50)
    m_region = DISC_REGION_PAL;

  return true;
}

static bool LoadLibraryPSF(const char* path, bool use_pc_sp, uint32_t depth = 0)
{
  // don't recurse past 10 levels just in case of broken files
  if (depth >= 10)
    return false;

  File file;
  if (!file.Load(path))
    return false;

  // load the main parent library - this has to be done first so the specified PSF takes precedence
  std::optional<std::string> lib_name(file.GetTagString("_lib"));
  if (lib_name.has_value())
  {
    const std::string lib_path(FileSystem::BuildRelativePath(path, lib_name.value()));

    // We should use the initial SP/PC from the **first** parent lib.
    const bool lib_use_pc_sp = (depth == 0);
    if (!LoadLibraryPSF(lib_path.c_str(), lib_use_pc_sp, depth + 1))
      return false;

    // Don't apply the PC/SP from the minipsf file.
    if (lib_use_pc_sp)
      use_pc_sp = false;
  }

  // apply the main psf
  if (!System::InjectEXEFromBuffer(file.GetProgramData().data(), static_cast<uint32_t>(file.GetProgramData().size()),
                                   use_pc_sp))
    return false;

  // load any other parent psfs
  uint32_t lib_counter = 2;
  for (;;)
  {
    lib_name = file.GetTagString(TinyString::FromFormat("_lib%u", lib_counter++));
    if (!lib_name.has_value())
      break;

    const std::string lib_path(FileSystem::BuildRelativePath(path, lib_name.value()));
    if (!LoadLibraryPSF(lib_path.c_str(), false, depth + 1))
      return false;
  }

  return true;
}

bool Load(const char* path)
{
  return LoadLibraryPSF(path, true);
}

} // namespace PSFLoader
