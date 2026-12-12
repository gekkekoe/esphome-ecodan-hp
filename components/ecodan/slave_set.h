#pragma once

#include <cstdint>

#include "proto.h"

namespace esphome {
namespace ecodan
{
    // Asgard master: a slave SET is never written to the heat pump as is. It
    // is decoded here into the values our own setters take, and those build
    // the command (commands.cpp). The decoder is the inverse of the encoders,
    // field by field (payload index p[i], i.e. Message::operator[]):
    //
    //  BASIC_SETTINGS 0x32
    //   p[1] & 0x01  power             p[3] 0/1             set_power_mode            (commands.cpp:123-125)
    //   p[1] & 0x04  DHW mode          p[5]                 set_dhw_mode              (:96-98)
    //   p[1] & 0x08  zone 1 hp mode    p[6]                 set_hp_mode ZONE_1        (:135-136, :143-145)
    //   p[1] & 0x10  zone 2 hp mode    p[7]                 set_hp_mode ZONE_2        (:139-140, :143-145)
    //   p[1] & 0x20  DHW target        float16 p[8..9]      set_dhw_target_temperature (:87-89)
    //   p[1] & 0x80  zone 1 flow       float16 p[10..11]    set_flow_target_temperature ZONE_1 (:71-73)
    //   p[2] & 0x02  zone 2 flow       float16 p[12..13]    set_flow_target_temperature ZONE_2 (:76-78)
    //   p[2] & 0x08  MRC prohibit      p[14]                set_mrc_mode              (:193-196)
    //   (the flow frames' mode byte p[6]/p[7] is recomputed by the setter from
    //   our status, as for every flow command of ours)
    //
    //  ROOM_SETTINGS 0x35
    //   p[1] & 0x02  zone 1 room       float16 p[4..5]      set_room_temperature ZONE_1 (:16-17)
    //   p[1] & 0x08  zone 2 room       float16 p[6..7]      set_room_temperature ZONE_2 (:20-21)
    //   (p[3], the cooling flag, is recomputed by the setter: :24)
    //
    //  CONTROLLER_SETTING 0x34
    //   p[1] bit 0x01..0x40  flag      p[3..9] 0/1 (bit n -> p[3+n])
    //                                                       set_controller_mode / set_dhw_force / set_holiday (:154-178, :106-107, :115-116)
    //   p[1] = 0xFC with p[3..9] = 0   server control p[10] set_controller_mode SERVER_CONTROL (:180-183)
    //
    // Anything else (other set types such as REMOTE_ROOM_SETTINGS 0x07, which
    // we never encode, values outside what the encoders write, server control
    // combined with other flags) is not decodable and is dropped by the caller.
    // So is a frame too short for the fields it sets, or carrying a value no
    // FTC accepts: these bounds only reject garbage, they are not our HA
    // entities' narrower limits (a MELCloud user may set more than those):
    // DHW 30-70 C (FTC DHW range up to 70), room 5-30 C (FTC room range),
    // flow 5-75 C (cooling down to 5; heating flow above 60 on supported
    // units, up to 75 on R290). DHW mode not NORMAL/ECO, hp mode not 0-4,
    // MRC flag not one of Status::MRC_FLAG (status.h:118-141).
    // Flag bits we have no encoder for are reported in unknown_flags so the
    // caller can log them; the fields we do know are still applied.

    struct SlaveSetDecode {
        // BASIC_SETTINGS
        bool power = false;
        bool power_on = false;
        bool dhw_mode = false;
        uint8_t dhw_mode_value = 0;
        bool hp_mode_z1 = false;
        uint8_t hp_mode_z1_value = 0;
        bool hp_mode_z2 = false;
        uint8_t hp_mode_z2_value = 0;
        bool dhw_temp = false;
        float dhw_temp_value = 0;
        bool flow_z1 = false;
        float flow_z1_value = 0;
        bool flow_z2 = false;
        float flow_z2_value = 0;
        bool mrc = false;
        uint8_t mrc_value = 0;
        // ROOM_SETTINGS
        bool room_z1 = false;
        float room_z1_value = 0;
        bool room_z2 = false;
        float room_z2_value = 0;
        // CONTROLLER_SETTING
        uint8_t controller_on = 0;   // CONTROLLER_FLAG bits to switch on
        uint8_t controller_off = 0;  // CONTROLLER_FLAG bits to switch off
        bool server_control = false;
        bool server_control_on = false;
        // flag bits (p[1] << 8 | p[2]) we have no encoder for
        uint16_t unknown_flags = 0;
    };

    static constexpr float SLAVE_SET_DHW_MIN = 30, SLAVE_SET_DHW_MAX = 70;
    static constexpr float SLAVE_SET_ROOM_MIN = 5, SLAVE_SET_ROOM_MAX = 30;
    static constexpr float SLAVE_SET_FLOW_MIN = 5, SLAVE_SET_FLOW_MAX = 75;

    // false: not decodable, nothing in out may be applied
    inline bool decode_slave_set(Message& msg, SlaveSetDecode& out)
    {
        out = SlaveSetDecode{};
        if (msg.type() != MsgType::SET_CMD)
            return false;
        // payload length from the header (type byte included); received frames
        // reach us complete and checksum-verified
        const size_t payload = msg.size() - msg.header_size() - CHECKSUM_SIZE;
        if (payload < 3)
            return false;

        const uint8_t f1 = msg[1];
        const uint8_t f2 = msg[2];
        auto is_bool = [&](size_t i) { return msg[i] <= 1; };
        auto in_range = [](float v, float lo, float hi) { return v >= lo && v <= hi; };
        auto is_mrc = [](uint8_t v) { return v == 0x00 || v == 0x04 || v == 0x10 || v == 0x20 || v == 0x40; };

        switch (msg.payload_type<SetType>())
        {
        case SetType::BASIC_SETTINGS:
            if (payload < 15)
                return false;
            if ((f1 & 0x01) && !is_bool(3))
                return false;
            out.power = f1 & 0x01;
            out.power_on = msg[3] == 1;
            out.dhw_mode = f1 & 0x04;
            out.dhw_mode_value = msg[5];
            out.hp_mode_z1 = f1 & 0x08;
            out.hp_mode_z1_value = msg[6];
            out.hp_mode_z2 = f1 & 0x10;
            out.hp_mode_z2_value = msg[7];
            out.dhw_temp = f1 & 0x20;
            out.dhw_temp_value = msg.get_float16(8);
            out.flow_z1 = f1 & 0x80;
            out.flow_z1_value = msg.get_float16(10);
            out.flow_z2 = f2 & 0x02;
            out.flow_z2_value = msg.get_float16(12);
            out.mrc = f2 & 0x08;
            out.mrc_value = msg[14];
            out.unknown_flags = (static_cast<uint16_t>(f1 & ~0xBD) << 8) | (f2 & ~0x0A);
            if ((out.dhw_mode && out.dhw_mode_value > 1) ||
                (out.hp_mode_z1 && out.hp_mode_z1_value > 4) ||
                (out.hp_mode_z2 && out.hp_mode_z2_value > 4) ||
                (out.dhw_temp && !in_range(out.dhw_temp_value, SLAVE_SET_DHW_MIN, SLAVE_SET_DHW_MAX)) ||
                (out.flow_z1 && !in_range(out.flow_z1_value, SLAVE_SET_FLOW_MIN, SLAVE_SET_FLOW_MAX)) ||
                (out.flow_z2 && !in_range(out.flow_z2_value, SLAVE_SET_FLOW_MIN, SLAVE_SET_FLOW_MAX)) ||
                (out.mrc && !is_mrc(out.mrc_value)))
                return false;
            return true;

        case SetType::ROOM_SETTINGS:
            if (payload < 8)
                return false;
            out.room_z1 = f1 & 0x02;
            out.room_z1_value = msg.get_float16(4);
            out.room_z2 = f1 & 0x08;
            out.room_z2_value = msg.get_float16(6);
            out.unknown_flags = (static_cast<uint16_t>(f1 & ~0x0A) << 8) | f2;
            if ((out.room_z1 && !in_range(out.room_z1_value, SLAVE_SET_ROOM_MIN, SLAVE_SET_ROOM_MAX)) ||
                (out.room_z2 && !in_range(out.room_z2_value, SLAVE_SET_ROOM_MIN, SLAVE_SET_ROOM_MAX)))
                return false;
            return true;

        case SetType::CONTROLLER_SETTING:
            if (payload < 11)
                return false;
            if (f1 & 0x80) {
                // only the exact frame set_controller_mode(SERVER_CONTROL, x) builds
                if (f1 != 0xFC || f2 != 0 || !is_bool(10))
                    return false;
                for (size_t i = 3; i <= 9; i++)
                    if (msg[i] != 0)
                        return false;
                out.server_control = true;
                out.server_control_on = msg[10] == 1;
                return true;
            }
            for (uint8_t bit = 0; bit < 7; bit++) {
                if (!(f1 & (1 << bit)))
                    continue;
                if (!is_bool(3 + bit))
                    return false;
                if (msg[3 + bit])
                    out.controller_on |= 1 << bit;
                else
                    out.controller_off |= 1 << bit;
            }
            out.unknown_flags = f2;
            return true;

        default:
            return false;
        }
    }
}  // namespace ecodan
}  // namespace esphome
