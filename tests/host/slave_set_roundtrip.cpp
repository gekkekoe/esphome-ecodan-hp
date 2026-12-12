// Host round trip: frames built exactly as the encoders in commands.cpp
// (transcribed, commands.cpp line refs as in slave_set.h) decode back to the same setter call.
#include <cassert>
#include <cmath>
#include <cstdio>
#include "slave_set.h"
using namespace esphome::ecodan;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static bool feq(float a, float b) { return std::fabs(a - b) < 0.006f; }

// commands.cpp:11-24
static Message enc_room(float t, int zone, bool cooling) {
    Message cmd{MsgType::SET_CMD, SetType::ROOM_SETTINGS};
    if (zone == 1) { cmd[1] = 0x02; cmd.set_float16(t, 4); } else { cmd[1] = 0x08; cmd.set_float16(t, 6); }
    cmd[3] = cooling ? 1 : 0;
    return cmd;
}
// :47-78
static Message enc_flow(float t, int zone, uint8_t flag) {
    Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
    if (zone == 1) { cmd[1] = 0x80; cmd[6] = flag; cmd.set_float16(t, 10); }
    else { cmd[2] = 0x02; cmd[7] = flag; cmd.set_float16(t, 12); }
    return cmd;
}
static Message enc_dhw_temp(float t) { Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS}; cmd[1] = 0x20; cmd.set_float16(t, 8); return cmd; } // :85-89
static Message enc_dhw_mode(uint8_t m) { Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS}; cmd[1] = 0x04; cmd[5] = m; return cmd; }        // :94-98
static Message enc_dhw_force(bool on) { Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING}; cmd[1] = 0x01; cmd[3] = on; return cmd; }   // :103-107
static Message enc_holiday(bool on) { Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING}; cmd[1] = 0x02; cmd[4] = on; return cmd; }     // :112-116
static Message enc_power(bool on) { Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS}; cmd[1] = 0x01; cmd[3] = on; return cmd; }           // :121-125
static Message enc_hp_mode(uint8_t m, int zone) {                                                                                                 // :130-145
    Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
    if (zone == 1) { cmd[1] = 0x08; cmd[6] = m; } else if (zone == 2) { cmd[1] = 0x10; cmd[7] = m; } else { cmd[1] = 0x18; cmd[6] = m; cmd[7] = m; }
    return cmd;
}
static Message enc_controller(uint8_t flag, bool on) {                                                                                            // :151-183
    Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING};
    cmd[1] = flag; cmd[2] = 0; uint8_t v = on ? 1 : 0;
    for (int b = 0; b < 7; b++) if (flag & (1 << b)) cmd[3 + b] = v;
    if (flag & 0x80) { cmd[1] = flag | 0x7C; cmd[10] = v; }
    return cmd;
}
static Message enc_mrc(uint8_t f) { Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS}; cmd[1] = 0; cmd[2] = 0x08; cmd[14] = f; return cmd; } // :190-196

int main() {
    SlaveSetDecode d;
    for (int z = 1; z <= 2; z++) for (int c = 0; c < 2; c++) {
        Message m = enc_room(20.5f, z, c); CHECK(decode_slave_set(m, d));
        CHECK((z == 1 ? d.room_z1 : d.room_z2) && !(z == 1 ? d.room_z2 : d.room_z1));
        CHECK(feq(z == 1 ? d.room_z1_value : d.room_z2_value, 20.5f)); CHECK(d.unknown_flags == 0);
    }
    for (int z = 1; z <= 2; z++) for (uint8_t f : {0, 1, 3, 4}) {
        Message m = enc_flow(38.5f, z, f); CHECK(decode_slave_set(m, d));
        CHECK((z == 1 ? d.flow_z1 : d.flow_z2) && !(z == 1 ? d.flow_z2 : d.flow_z1));
        CHECK(feq(z == 1 ? d.flow_z1_value : d.flow_z2_value, 38.5f)); CHECK(d.unknown_flags == 0);
        CHECK(!d.power && !d.dhw_mode && !d.dhw_temp && !d.mrc);
        // the flow frame's mode byte (p[6]/p[7]) must not read as a mode change
        CHECK(!d.hp_mode_z1 && !d.hp_mode_z2);
    }
    { Message m = enc_dhw_temp(49.0f); CHECK(decode_slave_set(m, d)); CHECK(d.dhw_temp && feq(d.dhw_temp_value, 49.0f) && d.unknown_flags == 0); }
    for (uint8_t mo : {0, 1}) { Message m = enc_dhw_mode(mo); CHECK(decode_slave_set(m, d)); CHECK(d.dhw_mode && d.dhw_mode_value == mo && !d.power); }
    for (bool on : {false, true}) {
        Message m = enc_power(on); CHECK(decode_slave_set(m, d)); CHECK(d.power && d.power_on == on && !d.dhw_mode);
        m = enc_dhw_force(on); CHECK(decode_slave_set(m, d)); CHECK((on ? d.controller_on : d.controller_off) == 0x01 && (on ? d.controller_off : d.controller_on) == 0);
        m = enc_holiday(on); CHECK(decode_slave_set(m, d)); CHECK((on ? d.controller_on : d.controller_off) == 0x02);
        for (uint8_t f : {0x04, 0x08, 0x10, 0x20, 0x40, 0x0C, 0x7F}) {
            m = enc_controller(f, on); CHECK(decode_slave_set(m, d));
            CHECK((on ? d.controller_on : d.controller_off) == f && (on ? d.controller_off : d.controller_on) == 0 && !d.server_control);
        }
        m = enc_controller(0x80, on); CHECK(decode_slave_set(m, d)); CHECK(d.server_control && d.server_control_on == on && !d.controller_on && !d.controller_off);
    }
    for (uint8_t mo : {0, 1, 2, 3, 4}) for (int z = 1; z <= 3; z++) {
        Message m = enc_hp_mode(mo, z); CHECK(decode_slave_set(m, d));
        CHECK(d.hp_mode_z1 == (z != 2) && d.hp_mode_z2 == (z != 1));
        if (z != 2) CHECK(d.hp_mode_z1_value == mo);
        if (z != 1) CHECK(d.hp_mode_z2_value == mo);
        CHECK(!d.flow_z1 && !d.flow_z2 && d.unknown_flags == 0);
    }
    for (uint8_t f : {0x00, 0x04, 0x10, 0x20, 0x40}) { Message m = enc_mrc(f); CHECK(decode_slave_set(m, d)); CHECK(d.mrc && d.mrc_value == f && !d.flow_z2 && d.unknown_flags == 0); }

    // not decodable
    { Message m{MsgType::SET_CMD, SetType::REMOTE_ROOM_SETTINGS}; CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_power(true); m[3] = 2; CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_controller(0x80, true); m[5] = 1; CHECK(!decode_slave_set(m, d)); }   // SCM plus a prohibit value
    { Message m = enc_controller(0x80, true); m[1] = 0x81; CHECK(!decode_slave_set(m, d)); } // SCM with other flags
    { Message m{MsgType::GET_CMD, GetType::DHW_STATE}; CHECK(!decode_slave_set(m, d)); }
    // unknown flag bits are reported, known ones still decoded
    { Message m = enc_dhw_temp(45.0f); m[1] |= 0x42; m[2] |= 0x01; CHECK(decode_slave_set(m, d)); CHECK(d.dhw_temp && d.unknown_flags == 0x4201); }

    // sanity bounds (slave_set.h): DHW 30-70, room 5-30, flow 5-75
    { Message m = enc_dhw_temp(29.5f); CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_dhw_temp(70.5f); CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_dhw_temp(30.0f); CHECK(decode_slave_set(m, d)); m = enc_dhw_temp(70.0f); CHECK(decode_slave_set(m, d)); CHECK(feq(d.dhw_temp_value, 70.0f)); }
    { Message m = enc_room(4.5f, 1, false); CHECK(!decode_slave_set(m, d)); m = enc_room(30.5f, 2, false); CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_room(5.0f, 1, false); CHECK(decode_slave_set(m, d)); m = enc_room(30.0f, 2, false); CHECK(decode_slave_set(m, d)); }
    { Message m = enc_flow(4.5f, 1, 3); CHECK(!decode_slave_set(m, d)); m = enc_flow(75.5f, 2, 1); CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_flow(5.0f, 1, 3); CHECK(decode_slave_set(m, d)); m = enc_flow(75.0f, 2, 1); CHECK(decode_slave_set(m, d)); CHECK(feq(d.flow_z2_value, 75.0f)); }
    // garbage (0xFFFF -> 655.35 C)
    { Message m = enc_room(20.0f, 1, false); m[4] = 0xFF; m[5] = 0xFF; CHECK(!decode_slave_set(m, d)); }
    // enums (status.h)
    { Message m = enc_dhw_mode(2); CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_hp_mode(5, 1); CHECK(!decode_slave_set(m, d)); m = enc_hp_mode(255, 2); CHECK(!decode_slave_set(m, d)); }
    { Message m = enc_mrc(0x08); CHECK(!decode_slave_set(m, d)); m = enc_mrc(0x44); CHECK(!decode_slave_set(m, d)); }
    // an out of range field the flags do not set is not checked
    { Message m = enc_power(true); m.set_float16(99.0f, 8); CHECK(decode_slave_set(m, d)); CHECK(d.power && !d.dhw_temp); }
    // length: a frame shorter than the fields it carries
    { Message m{MsgType::SET_CMD}; uint8_t p[5] = {0x32, 0x20, 0, 0, 0}; m.write_payload(p, sizeof(p)); CHECK(!decode_slave_set(m, d)); }
    { Message m{MsgType::SET_CMD}; uint8_t p[6] = {0x35, 0x02, 0, 0, 0x07, 0xD0}; m.write_payload(p, sizeof(p)); CHECK(!decode_slave_set(m, d)); }
    { Message m{MsgType::SET_CMD}; uint8_t p[8] = {0x35, 0x02, 0, 0, 0x07, 0xD0, 0, 0}; m.write_payload(p, sizeof(p)); CHECK(decode_slave_set(m, d)); CHECK(d.room_z1 && feq(d.room_z1_value, 20.0f)); }
    { Message m{MsgType::SET_CMD}; uint8_t p[10] = {0x34, 0x01, 0, 1}; m.write_payload(p, sizeof(p)); CHECK(!decode_slave_set(m, d)); }

    printf(failures ? "%d FAILURES\n" : "round trip OK\n", failures);
    return failures != 0;
}
