#include "analog_controller.h"
#include "common/state_wrapper.h"
#include "common/string_util.h"
#include "host_interface.h"
#include "settings.h"
#include "system.h"
#include <algorithm>
#include <cmath>

AnalogController::AnalogController(uint32_t index) : m_index(index)
{
  m_axis_state.fill(0x80);
  Reset();
}

AnalogController::~AnalogController() = default;

ControllerType AnalogController::GetType() const
{
  return ControllerType::AnalogController;
}

void AnalogController::Reset()
{
  m_command = Command::Idle;
  m_command_step = 0;
  m_rx_buffer.fill(0x00);
  m_tx_buffer.fill(0x00);
  m_analog_mode = false;
  m_configuration_mode = false;
  m_motor_state.fill(0);

  m_dualshock_enabled = false;
  ResetRumbleConfig();

  m_status_byte = 0x5A;
}

bool AnalogController::DoState(state_wrapper_t* sw, bool apply_input_state)
{
  if (!Controller::DoState(sw, apply_input_state))
    return false;

  const bool old_analog_mode = m_analog_mode;

  state_do_bool(sw, &m_analog_mode);
  state_do_bool(sw, &m_dualshock_enabled);
  STATE_DO_BOOL_EX(sw, m_legacy_rumble_unlocked, 44, false);
  state_do_bool(sw, &m_configuration_mode);
  STATE_DO(sw, m_command_param);
  STATE_DO_EX(sw, m_status_byte, 55, static_cast<uint8_t>(0x5A));

  uint16_t button_state = m_button_state;
  STATE_DO_EX(sw, button_state, 44, static_cast<uint16_t>(0xFFFF));
  if (apply_input_state)
    m_button_state = button_state;
  else
    m_analog_mode = old_analog_mode;

  STATE_DO(sw, m_command);
  STATE_DO_EX(sw, m_command_step, 57, 0);
  STATE_DO_EX(sw, m_response_length, 57, static_cast<uint32_t>(0));
  if (sw->version >= 57)
  {
    STATE_DO(sw, m_rx_buffer);
    STATE_DO(sw, m_tx_buffer);
  }

  if (sw->version < 45)
    std::memset(m_rumble_config.data(), 0xFF, sizeof(m_rumble_config));
  else
    STATE_DO(sw, m_rumble_config);
  STATE_DO_EX(sw, m_rumble_config_large_motor_index, 45, -1);
  STATE_DO_EX(sw, m_rumble_config_small_motor_index, 45, -1);
  STATE_DO_BOOL_EX(sw, m_analog_toggle_queued, 45, false);

  MotorState motor_state = m_motor_state;
  STATE_DO(sw, motor_state);

  if (sw->reading)
  {
    /* Idle and Ready do not read the response length; every other command set it before its first byte. */
    const bool responding = m_command != Command::Idle && m_command != Command::Ready;

    if (sw->version < 57)
    {
      /* Older states have no step or response, so a command in progress cannot resume. */
      m_command = Command::Idle;
      m_command_step = 0;
    }
    else if (m_command > Command::GetSetRumble || m_command_step < 0 ||
             static_cast<uint32_t>(m_command_step) >= MAX_RESPONSE_LENGTH ||
             (responding && (m_response_length == 0 || m_response_length > MAX_RESPONSE_LENGTH ||
                             static_cast<uint32_t>(m_command_step) >= m_response_length)))
    {
      return false;
    }

    for (uint8_t i = 0; i < NUM_MOTORS; i++)
      SetMotorState(i, motor_state[i]);

    if (old_analog_mode != m_analog_mode)
    {
      g_host_interface->AddFormattedOSDMessage(
        5.0f,
        m_analog_mode ?
          g_host_interface->TranslateString("AnalogController", "Controller %u switched to analog mode.") :
          g_host_interface->TranslateString("AnalogController", "Controller %u switched to digital mode."),
        m_index + 1u);
    }
  }
  return true;
}

void AnalogController::SetAxisState(int32_t axis_code, float value)
{
  if (axis_code < 0 || axis_code >= static_cast<int32_t>(Axis::Count))
    return;

  // -1..1 -> 0..255
  const float scaled_value = std::clamp(value * m_axis_scale, -1.0f, 1.0f);
  const uint8_t u8_value = static_cast<uint8_t>(std::clamp(std::round(((scaled_value + 1.0f) / 2.0f) * 255.0f), 0.0f, 255.0f));

  SetAxisState(static_cast<Axis>(axis_code), u8_value);
}

void AnalogController::SetAxisState(Axis axis, uint8_t value)
{
  if (value != m_axis_state[static_cast<uint8_t>(axis)])
    System::SetRunaheadReplayFlag();

  m_axis_state[static_cast<uint8_t>(axis)] = value;
}

void AnalogController::SetButtonState(Button button, bool pressed)
{
  if (m_force_analog != m_old_force_analog)
  {
    m_old_force_analog = m_force_analog;
    if (m_command == Command::Idle)
      ProcessAnalogModeToggle();
    else
      m_analog_toggle_queued = true;
  }

  if (button == Button::Analog)
  {
    // analog toggle
    if (pressed)
    {
      if (m_command == Command::Idle)
        ProcessAnalogModeToggle();
      else
        m_analog_toggle_queued = true;
    }

    return;
  }

  const uint16_t bit = uint16_t(1) << static_cast<uint8_t>(button);

  if (pressed)
  {
    if (m_button_state & bit)
      System::SetRunaheadReplayFlag();

    m_button_state &= ~(bit);
  }
  else
  {
    if (!(m_button_state & bit))
      System::SetRunaheadReplayFlag();

    m_button_state |= bit;
  }
}

void AnalogController::SetButtonState(int32_t button_code, bool pressed)
{
  if (button_code < 0 || button_code >= static_cast<int32_t>(Button::Count))
    return;

  SetButtonState(static_cast<Button>(button_code), pressed);
}

uint32_t AnalogController::GetButtonStateBits() const
{
  // flip bits, native data is active low
  return m_button_state ^ 0xFFFF;
}

std::optional<uint32_t> AnalogController::GetAnalogInputBytes() const
{
  return m_axis_state[static_cast<size_t>(Axis::LeftY)] << 24 | m_axis_state[static_cast<size_t>(Axis::LeftX)] << 16 |
         m_axis_state[static_cast<size_t>(Axis::RightY)] << 8 | m_axis_state[static_cast<size_t>(Axis::RightX)];
}

float AnalogController::GetVibrationMotorStrength(uint32_t motor)
{
  if (m_motor_state[motor] == 0)
    return 0.0f;

  // Curve from https://github.com/KrossX/Pokopom/blob/master/Pokopom/Input_XInput.cpp#L210
  const double x =
    static_cast<double>(std::min<uint32_t>(static_cast<uint32_t>(m_motor_state[motor]) + static_cast<uint32_t>(m_rumble_bias), 255));
  const double strength = 0.006474549734772402 * std::pow(x, 3.0) - 1.258165252213538 * std::pow(x, 2.0) +
                          156.82454281087692 * x + 3.637978807091713e-11;

  return static_cast<float>(strength / 65535.0);
}

void AnalogController::ResetTransferState()
{
  if (m_analog_toggle_queued)
  {
    ProcessAnalogModeToggle();
    m_analog_toggle_queued = false;
  }

  m_command = Command::Idle;
  m_command_step = 0;
}

void AnalogController::SetAnalogMode(bool enabled)
{
  if (m_force_analog && (m_analog_mode == m_force_analog))
    return;

  if (m_analog_mode == enabled)
    return;

  g_host_interface->AddFormattedOSDMessage(
    5.0f,
    enabled ? g_host_interface->TranslateString("AnalogController", "Controller %u switched to analog mode.") :
              g_host_interface->TranslateString("AnalogController", "Controller %u switched to digital mode."),
    m_index + 1u);
  m_analog_mode = enabled;
}

void AnalogController::ProcessAnalogModeToggle()
{
  if (m_analog_locked)
  {
    g_host_interface->AddFormattedOSDMessage(
      5.0f,
      m_analog_mode ?
        g_host_interface->TranslateString("AnalogController", "Controller %u is locked to analog mode by the game.") :
        g_host_interface->TranslateString("AnalogController", "Controller %u is locked to digital mode by the game."),
      m_index + 1u);
  }
  else
  {
    SetAnalogMode(!m_analog_mode);
    ResetRumbleConfig();

    if (m_dualshock_enabled)
      m_status_byte = 0x00;
  }
}

void AnalogController::SetMotorState(uint8_t motor, uint8_t value)
{
  m_motor_state[motor] = value;
}

uint8_t AnalogController::GetExtraButtonMaskLSB() const
{
  if (!m_analog_dpad_in_digital_mode || m_analog_mode || m_configuration_mode)
    return 0xFF;

  static constexpr uint8_t NEG_THRESHOLD = static_cast<uint8_t>(128.0f - (127.0 * 0.5f));
  static constexpr uint8_t POS_THRESHOLD = static_cast<uint8_t>(128.0f + (127.0 * 0.5f));

  const bool left = (m_axis_state[static_cast<uint8_t>(Axis::LeftX)] <= NEG_THRESHOLD);
  const bool right = (m_axis_state[static_cast<uint8_t>(Axis::LeftX)] >= POS_THRESHOLD);
  const bool up = (m_axis_state[static_cast<uint8_t>(Axis::LeftY)] <= NEG_THRESHOLD);
  const bool down = (m_axis_state[static_cast<uint8_t>(Axis::LeftY)] >= POS_THRESHOLD);

  return ~((static_cast<uint8_t>(left) << static_cast<uint8_t>(Button::Left)) |
           (static_cast<uint8_t>(right) << static_cast<uint8_t>(Button::Right)) |
           (static_cast<uint8_t>(up) << static_cast<uint8_t>(Button::Up)) |
           (static_cast<uint8_t>(down) << static_cast<uint8_t>(Button::Down)));
}

void AnalogController::ResetRumbleConfig()
{
  m_rumble_config.fill(0xFF);

  m_rumble_config_large_motor_index = -1;
  m_rumble_config_small_motor_index = -1;

  SetMotorState(LargeMotor, 0);
  SetMotorState(SmallMotor, 0);
}

void AnalogController::SetMotorStateForConfigIndex(int index, uint8_t value)
{
  if (m_rumble_config_small_motor_index == index)
    SetMotorState(SmallMotor, ((value & 0x01) != 0) ? 255 : 0);
  else if (m_rumble_config_large_motor_index == index)
    SetMotorState(LargeMotor, value);
}

uint8_t AnalogController::GetResponseNumHalfwords() const
{
  if (m_configuration_mode || m_analog_mode)
    return 0x3;

  return (0x1 + m_digital_mode_extra_halfwords);
}

uint8_t AnalogController::GetModeID() const
{
  if (m_configuration_mode)
    return 0xF;

  if (m_analog_mode)
    return 0x7;

  return 0x4;
}

uint8_t AnalogController::GetIDByte() const
{
  return static_cast<uint8_t>((GetModeID() << 4) | GetResponseNumHalfwords());
}

bool AnalogController::Transfer(const uint8_t data_in, uint8_t* data_out)
{
  bool ack;
  m_rx_buffer[m_command_step] = data_in;

  switch (m_command)
  {
    case Command::Idle:
    {
      *data_out = 0xFF;

      if (data_in == 0x01)
      {
        m_command = Command::Ready;
        return true;
      }

      return false;
    }
    break;

    case Command::Ready:
    {
      if (data_in == 0x42)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::ReadPad;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
      }
      else if (data_in == 0x43)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::ConfigModeSetMode;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
      }
      else if (m_configuration_mode && data_in == 0x44)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::SetAnalogMode;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

        ResetRumbleConfig();
      }
      else if (m_configuration_mode && data_in == 0x45)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::GetAnalogMode;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x01, 0x02, static_cast<uint8_t>(m_analog_mode), 0x02, 0x01, 0x00};
      }
      else if (m_configuration_mode && data_in == 0x46)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::Command46;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
      }
      else if (m_configuration_mode && data_in == 0x47)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::Command47;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00};
      }
      else if (m_configuration_mode && data_in == 0x4C)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::Command4C;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
      }
      else if (m_configuration_mode && data_in == 0x4D)
      {
        m_response_length = (GetResponseNumHalfwords() + 1) * 2;
        m_command = Command::GetSetRumble;
        m_tx_buffer = {GetIDByte(), m_status_byte, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

        m_rumble_config_large_motor_index = -1;
        m_rumble_config_small_motor_index = -1;
      }
      else
      {
        *data_out = 0xFF;
        return false;
      }
    }
    break;

    case Command::ReadPad:
    {
      const int rumble_index = m_command_step - 2;

      switch (m_command_step)
      {
        case 2:
        {
          m_tx_buffer[m_command_step] = static_cast<uint8_t>(m_button_state) & GetExtraButtonMaskLSB();

          if (m_dualshock_enabled)
            SetMotorStateForConfigIndex(rumble_index, data_in);
        }
        break;

        case 3:
        {
          m_tx_buffer[m_command_step] = static_cast<uint8_t>(m_button_state >> 8);

          if (m_dualshock_enabled)
          {
            SetMotorStateForConfigIndex(rumble_index, data_in);
          }
          else
          {
            bool legacy_rumble_on = (m_rx_buffer[2] & 0xC0) == 0x40 && (m_rx_buffer[3] & 0x01) != 0;
            SetMotorState(SmallMotor, legacy_rumble_on ? 255 : 0);
          }
        }
        break;

        case 4:
        {
          if (m_configuration_mode || m_analog_mode)
            m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::RightX)];

          if (m_dualshock_enabled)
            SetMotorStateForConfigIndex(rumble_index, data_in);
        }
        break;

        case 5:
        {
          if (m_configuration_mode || m_analog_mode)
            m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::RightY)];

          if (m_dualshock_enabled)
            SetMotorStateForConfigIndex(rumble_index, data_in);
        }
        break;

        case 6:
        {
          if (m_configuration_mode || m_analog_mode)
            m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::LeftX)];

          if (m_dualshock_enabled)
            SetMotorStateForConfigIndex(rumble_index, data_in);
        }
        break;

        case 7:
        {
          if (m_configuration_mode || m_analog_mode)
            m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::LeftY)];

          if (m_dualshock_enabled)
            SetMotorStateForConfigIndex(rumble_index, data_in);
        }
        break;

        default:
        {
        }
        break;
      }
    }
    break;

    case Command::ConfigModeSetMode:
    {
      if (!m_configuration_mode)
      {
        switch (m_command_step)
        {
          case 2:
          {
            m_tx_buffer[m_command_step] = static_cast<uint8_t>(m_button_state) & GetExtraButtonMaskLSB();
          }
          break;

          case 3:
          {
            m_tx_buffer[m_command_step] = static_cast<uint8_t>(m_button_state >> 8);
          }
          break;

          case 4:
          {
            if (m_configuration_mode || m_analog_mode)
              m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::RightX)];
          }
          break;

          case 5:
          {
            if (m_configuration_mode || m_analog_mode)
              m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::RightY)];
          }
          break;

          case 6:
          {
            if (m_configuration_mode || m_analog_mode)
              m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::LeftX)];
          }
          break;

          case 7:
          {
            if (m_configuration_mode || m_analog_mode)
              m_tx_buffer[m_command_step] = m_axis_state[static_cast<uint8_t>(Axis::LeftY)];
          }
          break;

          default:
          {
          }
          break;
        }
      }

      if (m_command_step == (static_cast<int32_t>(m_response_length) - 1))
      {
        m_configuration_mode = (m_rx_buffer[2] == 1);

        if (m_configuration_mode)
        {
          m_dualshock_enabled = true;
          m_status_byte = 0x5A;
        }
      }
    }
    break;

    case Command::SetAnalogMode:
    {
      if (m_command_step == 2)
      {
        if (data_in == 0x00 || data_in == 0x01)
          SetAnalogMode((data_in == 0x01));
      }
      else if (m_command_step == 3)
      {
        if (data_in == 0x02 || data_in == 0x03)
          m_analog_locked = (data_in == 0x03);
      }
    }
    break;

    case Command::GetAnalogMode:
    {
      // Intentionally empty, analog mode byte is set in reply buffer when command is first received
    }
    break;

    case Command::Command46:
    {
      if (m_command_step == 2)
      {
        if (data_in == 0x00)
        {
          m_tx_buffer[4] = 0x01;
          m_tx_buffer[5] = 0x02;
          m_tx_buffer[6] = 0x00;
          m_tx_buffer[7] = 0x0A;
        }
        else if (data_in == 0x01)
        {
          m_tx_buffer[4] = 0x01;
          m_tx_buffer[5] = 0x01;
          m_tx_buffer[6] = 0x01;
          m_tx_buffer[7] = 0x14;
        }
      }
    }
    break;

    case Command::Command47:
    {
      if (m_command_step == 2 && data_in != 0x00)
      {
        m_tx_buffer[4] = 0x00;
        m_tx_buffer[5] = 0x00;
        m_tx_buffer[6] = 0x00;
        m_tx_buffer[7] = 0x00;
      }
    }
    break;

    case Command::Command4C:
    {
      if (m_command_step == 2)
      {
        if (data_in == 0x00)
          m_tx_buffer[5] = 0x04;
        else if (data_in == 0x01)
          m_tx_buffer[5] = 0x07;
      }
    }
    break;

    case Command::GetSetRumble:
      {
        int rumble_index = m_command_step - 2;
        if (rumble_index >= 0)
        {
          m_tx_buffer[m_command_step] = m_rumble_config[rumble_index];
          m_rumble_config[rumble_index] = data_in;

          if (data_in == 0x00)
            m_rumble_config_small_motor_index = rumble_index;
          else if (data_in == 0x01)
            m_rumble_config_large_motor_index = rumble_index;
        }

        if (m_command_step == 7)
        {
          if (m_rumble_config_large_motor_index == -1)
            SetMotorState(LargeMotor, 0);

          if (m_rumble_config_small_motor_index == -1)
            SetMotorState(SmallMotor, 0);
        }
      }
      break;
    default:
      break;
  }

  *data_out = m_tx_buffer[m_command_step];

  m_command_step = (m_command_step + 1) % m_response_length;
  ack = (m_command_step == 0) ? false : true;

  if (m_command_step == 0)
  {
    m_command = Command::Idle;

    m_rx_buffer.fill(0x00);
    m_tx_buffer.fill(0x00);
  }

  return ack;
}

std::unique_ptr<AnalogController> AnalogController::Create(uint32_t index)
{
  return std::make_unique<AnalogController>(index);
}

void AnalogController::LoadSettings(const char* section)
{
  Controller::LoadSettings(section);
  m_force_analog = g_host_interface->GetBoolSettingValue(section, "ForceAnalog", false);
  m_analog_dpad_in_digital_mode = g_host_interface->GetBoolSettingValue(section, "AnalogDPadInDigitalMode", false);
  m_axis_scale =
    std::clamp(std::abs(g_host_interface->GetFloatSettingValue(section, "AxisScale", 1.33f)), 0.01f, 1.50f);
  m_rumble_bias =
    static_cast<uint8_t>(std::min<uint32_t>(g_host_interface->GetIntSettingValue(section, "VibrationBias", 8), 255));
}
