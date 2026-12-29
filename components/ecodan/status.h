#pragma once
#include <string>
#include <cmath>
#define IS_BIT_SET(value, bit) (((value) & (1U << (bit))) != 0)

namespace esphome {
namespace ecodan 
{    

    struct Status
    {
        bool Initialized = false;

        bool DefrostActive{false};
        bool DhwForcedActive;        
        bool BoosterActive;
        bool Booster2Active;
        bool ImmersionActive;
        uint8_t HeatSource;
        bool In1ThermostatRequest;
        bool In5ThermostatRequest;
        bool In6ThermostatRequest;
        uint8_t OutputPower;
        float ComputedOutputPower{0};
        uint8_t Controller;

        float Zone1SetTemperature{NAN};
        float Zone1FlowTemperatureSetPoint{NAN};
        float Zone1RoomTemperature{NAN};
        float Zone2SetTemperature{NAN};
        float Zone2FlowTemperatureSetPoint{NAN};
        float Zone2RoomTemperature{NAN};
        float LegionellaPreventionSetPoint;
        float DhwTemperatureDrop;

        float MaximumFlowTemperature = NAN;
        float MinimumFlowTemperature = NAN;
        float OutsideTemperature{NAN};
        float HpFeedTemperature{NAN};
        float HpReturnTemperature{NAN};

        float HpDallasFeedTemperature{NAN};
        float HpDallasReturnTemperature{NAN};
        float Z1FeedTemperature{NAN};
        float Z1ReturnTemperature{NAN};
        float Z2FeedTemperature{NAN};
        float Z2ReturnTemperature{NAN};
        // Zone temperatures measured outside the heat pump: a DS18x20 probe mapped
        // to a zone's feed / return role on the Misc tab. NAN while nothing is
        // mapped; while set they win over the bus values above.
        float Z1DallasFeedTemperature{NAN};
        float Z1DallasReturnTemperature{NAN};
        float Z2DallasFeedTemperature{NAN};
        float Z2DallasReturnTemperature{NAN};
        float MixingTankTemperature{NAN};
        float HpRefrigerantLiquidTemperature;
        float HpRefrigerantCondensingTemperature;
        float DhwTemperature{NAN};
        float DhwSecondaryTemperature{NAN};
        float BoilerFlowTemperature{NAN};
        float BoilerReturnTemperature{NAN};
        uint8_t FlowRate {0};
        float DhwFlowTemperatureSetPoint{NAN};
        float RadiatorFlowTemperatureSetPoint;

        float Runtime;
        bool WaterPumpActive;
        uint8_t PumpPWM;
        uint8_t PumpFeedback;
        
        bool WaterPump2Active{false};
        bool WaterPump3Active{false};
        bool WaterPump4Active;
        bool ThreeWayValveActive;
        bool ThreeWayValve2Active;
        uint8_t MixingValveStatus;
        uint8_t MixingValveStep;
        uint8_t MultiZoneStatus;
        // FTC7 has z1 mixing valve
        uint8_t MixingValveStepZ1;

        // error codes
        uint8_t RefrigerantErrorCode;
        uint16_t FaultCodeLetters;
        uint16_t FaultCodeNumeric;

        // Dip switches
        uint8_t DipSwitch1{0};
        uint8_t DipSwitch2{0};
        uint8_t DipSwitch3{0};
        uint8_t DipSwitch4{0};
        uint8_t DipSwitch5{0};
        uint8_t DipSwitch6{0};
        uint8_t DipSwitch7{0};

        // refrigerant code
        uint8_t RefrigerantCode = 255;

        // datime of controller
        struct tm ControllerDateTime = {0, 0, 0, 0, 0, 0, 0, 0, 0};

        enum class PowerMode : uint8_t
        {
            STANDBY = 0,
            ON = 1
        };

        enum class OperationMode : uint8_t
        {
            UNAVAILABLE = 255,
            OFF = 0,
            DHW_ON = 1,
            HEAT_ON = 2, // Heating
            COOL_ON = 3, // Cooling
            FROST_PROTECT = 5,
            LEGIONELLA_PREVENTION = 6
        };

        enum class DhwMode : uint8_t
        {
            NORMAL = 0,
            ECO = 1
        };

        enum class HpMode : uint8_t
        {
            OFF = 255,
            HEAT_ROOM_TEMP = 0,
            HEAT_FLOW_TEMP = 1,
            HEAT_COMPENSATION_CURVE = 2,
            COOL_ROOM_TEMP = 3,
            COOL_FLOW_TEMP = 4
        };

        enum class MRC_FLAG : uint8_t
        {
            DISABLED = 0x0,
            FUNCTION = 0x04, 
            TEMPERATURE = 0x10, 
            RUNNING_MODE = 0x20, 
            SYSTEM_ON_OFF = 0x40
        };

        enum class REQUEST_CODE : int16_t 
        {
            COMPRESSOR_STARTS = 3,
            TH4_DISCHARGE_TEMP = 4,
            TH3_LIQUID_PIPE1_TEMP = 5,
            TH6_2_PHASE_PIPE_TEMP = 7,
            TH32_SUCTION_PIPE_TEMP = 8,
            TH8_HEAT_SINK_TEMP = 10,
            TH33_SURFACE_TEMP = 11,
            DISCHARGE_SUPERHEAT = 12,
            SUB_COOL = 13,
            FAN_SPEED = 19,
            NONE = 0x7fff
        };

        // Modes
        PowerMode Power;
        OperationMode Operation = OperationMode::UNAVAILABLE;
        bool HolidayMode;
        DhwMode HotWaterMode;
        HpMode HeatingCoolingMode = HpMode::OFF;
        HpMode HeatingCoolingModeZone2 = HpMode::OFF;

        MRC_FLAG MRCFlag = MRC_FLAG::DISABLED;
        bool ReportsExtendedOutdoorUnitThermistors = false;

        // prohibit flags
        bool ServerControl;
        bool ProhibitDhw;
        bool ProhibitHeatingZ1;
        bool ProhibitCoolingZ1;
        bool ProhibitHeatingZ2;
        bool ProhibitCoolingZ2;

        // Efficiency
        uint8_t CompressorFrequency {0};
        // Capacity limit the FTC sends outdoors (GET 0x05 byte 5): 0 = 100 %, 1..9 = 10..90 %, 10 = 0 %.
        uint8_t CapacityLimitActiveIndex {0};
        //uint8_t CompressorOperatingLevel {0};
        bool CompressorOn = false;

        float EnergyConsumedHeating{0};
        float EnergyConsumedCooling{0};
        float EnergyDeliveredHeating{0};
        float EnergyDeliveredCooling{0};
        float EnergyConsumedDhw{0};
        float EnergyDeliveredDhw{0};
        float EnergyConsumedIncreasing{0};

        // Service codes
        uint32_t RcCompressorStarts;
        float RcDischargeTemp;
        float RcOuLiquidPipeTemp;
        float RcOuTwoPhasePipeTemp;
        float RcOuSuctionPipeTemp;
        float RcOuHeatSinkTemp;
        float RcOuCompressorSurfaceTemp;
        float RcDischargeSuperHeatTemp;
        float RcSubCoolTemp;
        uint16_t RcFanSpeedRpm;

        // Configured thermostat
        uint8_t MasterZone1 = 0x0;
        uint8_t MasterZone2 = 0x0;

        int day_of_year() const {
            if (ControllerDateTime.tm_year < 100)
                return -1;

            return ControllerDateTime.tm_yday;
        }

        time_t timestamp() const {
            if (ControllerDateTime.tm_year < 100)
                return -1;
            struct tm dt = ControllerDateTime; 
            dt.tm_isdst = -1; 
            return mktime(&dt);
        }

        bool has_cooling() const {
            // SW2-4
            return IS_BIT_SET(DipSwitch2, 3);
        }

        bool is_monobloc() const {
            // SW1-7: ON = monobloc, OFF = split
            return IS_BIT_SET(DipSwitch1, 6);
        }

        bool has_dhw_tank() const {
            // SW1-3: ON = WITH DHW tank, OFF = WITHOUT (the factory default)
            return IS_BIT_SET(DipSwitch1, 2);
        }

        bool has_mixing_tank() const {
            // SW2-6
            return IS_BIT_SET(DipSwitch2, 5);
        }

        bool has_mixing_valve() const {
            //  SW2-7 is only valid active when SW3-6 is off
            return IS_BIT_SET(DipSwitch2, 6) && !IS_BIT_SET(DipSwitch3, 5);
        }

        bool has_independent_zone_temps() const {
            return has_mixing_tank() || has_mixing_valve();
        }

        static float prefer_measured(float measured, float bus) {
            return std::isnan(measured) ? bus : measured;
        }

        float z1_feed_temperature() const { return prefer_measured(Z1DallasFeedTemperature, Z1FeedTemperature); }
        float z1_return_temperature() const { return prefer_measured(Z1DallasReturnTemperature, Z1ReturnTemperature); }
        float z2_feed_temperature() const { return prefer_measured(Z2DallasFeedTemperature, Z2FeedTemperature); }
        float z2_return_temperature() const { return prefer_measured(Z2DallasReturnTemperature, Z2ReturnTemperature); }

        float primary_feed_temperature() const { return prefer_measured(HpDallasFeedTemperature, HpFeedTemperature); }
        float primary_return_temperature() const { return prefer_measured(HpDallasReturnTemperature, HpReturnTemperature); }

        float z1_feed_temperature_bus() const { return Z1FeedTemperature; }
        float z2_feed_temperature_bus() const { return Z2FeedTemperature; }
        float primary_feed_temperature_bus() const { return HpFeedTemperature; }
        float z1_return_temperature_bus() const { return Z1ReturnTemperature; }
        float z2_return_temperature_bus() const { return Z2ReturnTemperature; }
        float primary_return_temperature_bus() const { return HpReturnTemperature; }

        // Both ends or neither: a delta subtracts one sensor from the other, so a
        // single mapped probe must not mix into the bus thermistor's reading.
        bool has_dallas_hp_temps() const {
            return !std::isnan(HpDallasFeedTemperature) && !std::isnan(HpDallasReturnTemperature);
        }

        float zone_feed_temperature(Zone zone) const {
            return zone == Zone::ZONE_2 ? z2_feed_temperature() : z1_feed_temperature();
        }

        float zone_feed_temperature_bus(Zone zone) const {
            return zone == Zone::ZONE_2 ? z2_feed_temperature_bus() : z1_feed_temperature_bus();
        }

        float zone_return_temperature_bus(Zone zone) const {
            return zone == Zone::ZONE_2 ? z2_return_temperature_bus() : z1_return_temperature_bus();
        }

        float zone_return_temperature(Zone zone) const {
            return zone == Zone::ZONE_2 ? z2_return_temperature() : z1_return_temperature();
        }

        bool has_dallas_zone_temps(Zone zone) const {
            return zone == Zone::ZONE_2
                ? (!std::isnan(Z2DallasFeedTemperature) || !std::isnan(Z2DallasReturnTemperature))
                : (!std::isnan(Z1DallasFeedTemperature) || !std::isnan(Z1DallasReturnTemperature));
        }

        bool has_2zones() const {
            if (IS_BIT_SET(DipSwitch3, 5) && !IS_BIT_SET(DipSwitch2, 6)) // SW3-6 True, SW2-7 False
                return true; // z1, z2 -> same flow
            if (IS_BIT_SET(DipSwitch2, 5) && IS_BIT_SET(DipSwitch2, 6)) // SW2-6 or SW2-7 True
                return true; // z1, z2 -> independent flows
            
            return false;
        }

        bool is_ftc5_or_lower() const {
            return Controller < 3;
        }

        float get_tank_temperature() const { 
            if (is_ftc5_or_lower() || std::isnan(DhwSecondaryTemperature) || DhwSecondaryTemperature == 0.0f)
                return DhwTemperature;
            
            // for package units, the secondary temp is the top tank temp
            // For ftc6+ without secondary sensor the presence gate in response.cpp leaves NAN here
            return DhwSecondaryTemperature;
        }

        float get_lower_tank_temperature() const {
            if (is_ftc5_or_lower() || std::isnan(DhwSecondaryTemperature) || DhwSecondaryTemperature == 0.0f)
                return NAN;
            
            return DhwTemperature;
        }

        //  FTC | mixing tank | mixing valve | THW10   | live zone feed  | step feed
        //  ----+-------------+--------------+---------+-----------------+------------
        //  5   | on          | on           | absent  | THW6 (1m from 1)| primary
        //  7   | on          | off          | present | THW6 after tank | primary
        //  6   | on          | off          | absent  | THW6 after tank | zone feed
        //  6   | on          | on           | absent  | THW6, pump on   | zone feed

        bool should_guard_primary_feed_temp() const {
            if (has_mixing_tank()) {
                // Mixing tank with THW10 and without mixing valve need to step limit on primary feed
                if (!has_mixing_valve() && !std::isnan(MixingTankTemperature))
                    return true;
                // ftc5 and lower do not have mixing tank
                if (is_ftc5_or_lower() && has_mixing_valve())
                    return true;
            }

            return false;
        }

        CONTROLLER_FLAG get_svc_flags() const
        {
            CONTROLLER_FLAG flag{};
            if (ProhibitDhw)
                flag |= CONTROLLER_FLAG::PROHIBIT_DHW;
            if (ProhibitHeatingZ1)
                flag |= CONTROLLER_FLAG::PROHIBIT_Z1_HEATING;
            if (ProhibitCoolingZ1)
                flag |= CONTROLLER_FLAG::PROHIBIT_Z1_COOLING;
            if (ProhibitHeatingZ2)
                flag |= CONTROLLER_FLAG::PROHIBIT_Z2_HEATING;
            if (ProhibitCoolingZ2)
                flag |= CONTROLLER_FLAG::PROHIBIT_Z2_COOLING;
            if (ServerControl)
                flag |= CONTROLLER_FLAG::SERVER_CONTROL;

            return flag;
        }
        
        bool is_heating(Zone zone) const {
            auto mode = zone == Zone::ZONE_1 ? HeatingCoolingMode : HeatingCoolingModeZone2;

            if (mode == HpMode::HEAT_FLOW_TEMP || mode == HpMode::HEAT_ROOM_TEMP || mode == HpMode::HEAT_COMPENSATION_CURVE)
                return true;
            return false;
        }

        bool is_auto_adaptive_heating(Zone zone) const {
            auto mode = zone == Zone::ZONE_1 ? HeatingCoolingMode : HeatingCoolingModeZone2;

            if (mode == HpMode::HEAT_FLOW_TEMP) {
                if (ServerControl)
                    return zone == Zone::ZONE_1 ? !ProhibitHeatingZ1 : !ProhibitHeatingZ2;
                return true;
            }
            return false;
        }

        bool is_cooling(Zone zone) const {
            auto mode = zone == Zone::ZONE_1 ? HeatingCoolingMode : HeatingCoolingModeZone2;

            if (mode == HpMode::COOL_FLOW_TEMP || mode == HpMode::COOL_ROOM_TEMP)
                return true;

            return false;
        }

        bool is_auto_adaptive_cooling(Zone zone) const {
            auto mode = zone == Zone::ZONE_1 ? HeatingCoolingMode : HeatingCoolingModeZone2;

            if (mode == HpMode::COOL_FLOW_TEMP ) {
                if (ServerControl)
                    return zone == Zone::ZONE_1 ? !ProhibitCoolingZ1 : !ProhibitCoolingZ2;
                return true;
            }

            return false;
        }

        bool is_heating_active() const {
            return Operation == esphome::ecodan::Status::OperationMode::HEAT_ON;
        }

        bool is_heating_active(Zone zone) const {

            bool is_heating_mode = is_auto_adaptive_heating(zone) || is_heating(zone);
            auto is_heating = is_heating_active();

            if (!is_heating || !is_heating_mode)
                return false;

            if (has_2zones()) {
                auto mz_status_active = zone == Zone::ZONE_1 ? 
                    (MultiZoneStatus == 1 || MultiZoneStatus == 2) : (MultiZoneStatus == 1 || MultiZoneStatus == 3);

                return mz_status_active || zone_pump_running(zone);
            }

            return true;
        }

        bool is_cooling_active() const {
            return Operation == esphome::ecodan::Status::OperationMode::COOL_ON;
        }

        bool is_cooling_active(Zone zone) const {

            bool is_cooling_mode = is_auto_adaptive_cooling(zone) || is_cooling(zone);
            auto is_cooling = is_cooling_active();

            if (!is_cooling || !is_cooling_mode)
                return false;

            if (has_2zones()) {
                auto mz_status_active = zone == Zone::ZONE_1 ? 
                    (MultiZoneStatus == 1 || MultiZoneStatus == 2) : (MultiZoneStatus == 1 || MultiZoneStatus == 3);

                return mz_status_active || zone_pump_running(zone);
            }

            return true;
        }

        // Idle for this zone: the byte does not name it and its own pump stands still.
        bool zone_is_idle(Zone zone) const {
            if (!has_2zones())
                return false;

            auto mz_names_zone = zone == Zone::ZONE_1 ? (MultiZoneStatus == 1 || MultiZoneStatus == 2)
                                                      : (MultiZoneStatus == 1 || MultiZoneStatus == 3);
            return !mz_names_zone && !zone_pump_running(zone);
        }

        bool zone_pump_running(Zone zone) const {
            if (!has_independent_zone_temps())
                return false;
            return zone == Zone::ZONE_1 ? WaterPump2Active : (has_2zones() && WaterPump3Active);
        }

/* polynomial fit for
Temp C	specific heat (J/Kg. K)
0.01	4.212
10	    4.191
20	    4.183
30	    4.174
40	    4.174
50	    4.174
60	    4.179
70	    4.187
80	    4.195
90	    4.208
100	    4.22
*/
        float estimate_water_constant(float temp) const {
            return 4.21f + -2.04e-03 * temp + 3.09e-05 * temp * temp + -9.63e-08 * temp * temp * temp;
        }

        void update_output_power_estimation(float specific_heat_constant_override = NAN) {
            float feed = has_dallas_hp_temps() ? HpDallasFeedTemperature : HpFeedTemperature;
            float ret = has_dallas_hp_temps() ? HpDallasReturnTemperature : HpReturnTemperature;

            if (!std::isnan(feed) && !std::isnan(ret) && FlowRate > 0) {
                float specific_heat_constant = std::isnan(specific_heat_constant_override) ? estimate_water_constant(feed) : specific_heat_constant_override;

                float delta_t = 0.0f;

                if (this->Operation == ecodan::Status::OperationMode::COOL_ON) {
                    delta_t = ret - feed;
                }
                else {
                    delta_t = feed - ret;
                }

                if (delta_t < 0.0f)
                    delta_t = 0.0f;

                ComputedOutputPower = (FlowRate/60.0) * delta_t * specific_heat_constant;
            }
            else {
                ComputedOutputPower = 0.0f;
            }
        }

        void set_power_mode(uint8_t mode)
        {
            Power = static_cast<PowerMode>(mode);
        }

        void set_operation_mode(uint8_t mode)
        {
            Operation = static_cast<OperationMode>(mode);
        }

        void set_dhw_mode(uint8_t mode)
        {
            HotWaterMode = static_cast<DhwMode>(mode);
        }

        void set_heating_cooling_mode(uint8_t mode)
        {
            HeatingCoolingMode = static_cast<HpMode>(mode);
        }
    };

} // namespace ecodan
} // namespace esphome