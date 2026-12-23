#pragma once

#include <initializer_list>
#include <string>

namespace lcs::input {

struct PadPromptContext {
    bool in_menu = false;
    bool in_vehicle = false;
    bool trigger_drive = true; // the triggers accelerate / brake in a vehicle
    bool trigger_shoot = true; // the triggers fire / aim on foot
};

// Resolves a normalized GXT button token (uppercase, no spaces) to a controller prompt key
// for the given platform preset (0=Xbox, 1=PS5, 2=PS2, 3=Switch).
inline std::string resolve_pad_prompt_token(int platformPreset,
                                            const std::string& key,
                                            const PadPromptContext& ctx) {
    auto is = [&](std::initializer_list<const char*> xs) {
        for (const char* x : xs) if (key == x) return true;
        return false;
    };

    const bool ps = (platformPreset == 1 || platformPreset == 2);
    const bool xb = (platformPreset == 0);
    auto pick = [&](const char* p, const char* x, const char* s) { return std::string(ps ? p : (xb ? x : s)); };
    const bool in_vehicle = ctx.in_vehicle;
    const bool modern = !ctx.in_menu && (in_vehicle ? ctx.trigger_drive : ctx.trigger_shoot);
    const bool drive = !ctx.in_menu && ctx.trigger_drive; // these are named on foot too
    const std::string south = pick("X", "A", "B"), east = pick("CIRCLE", "B", "A");
    const std::string west = pick("SQUARE", "X", "Y"), north = pick("TRIANGLE", "Y", "X");
    const std::string l1 = pick("L1", "LB", "L"), r1 = pick("R1", "RB", "R");
    const std::string l2 = pick("L2", "LT", "ZL"), r2 = pick("R2", "RT", "ZR");
    const std::string dpad = "D-PAD";

    if (is({"ACCEL", "DRIVE", "VEHICLE_ACCELERATE"})) return drive ? r2 : south;
    if (is({"BRAKE", "VEHICLE_BRAKE"})) return drive ? l2 : west;
    if (is({"HANDBRAKE", "VEHICLE_HANDBRAKE"})) return drive ? south : r1;
    if (is({"BTNA", "BTNALARGE", "CROSS"})) return (modern && in_vehicle) ? r2 : south;
    if (is({"BTNX", "BTNXLARGE", "SQUARE"})) return (modern && in_vehicle) ? l2 : west;
    if (is({"BTNB", "BTNBLARGE", "CIRCLE", "FIRE", "ATTACK", "PUNCH", "THROW", "HOSE", "PEDFIRE", "PED_FIREWEAPON", "EXPLOSION"}))
        return (modern && !in_vehicle) ? r2 : east;
    if (is({"BTNY", "BTNYLARGE", "TRIANGLE", "CAR", "BOATIN", "EXIT", "DOOR", "GETINCAR", "GETONBIKE", "EXITVEH"})) return north;
    if (is({"SPRINT", "PED_SPRINT"})) return south;
    if (is({"JUMP", "PED_JUMPING"})) return west;
    if (is({"CROUCH", "BTNL3", "L3", "HORN", "SIREN", "VEHICLE_HORN"})) return "L3";
    if (is({"BTNR3", "R3", "LOOKBEHIND"})) return "R3";
    if (is({"BTNL1", "SUBMISSIONS", "PHONE", "BUY", "SWAP"})) return (modern && in_vehicle) ? std::string("L3") : l1;
    if (is({"CAMERA"})) return pick("SELECT", "VIEW", "MINUS");
    if (is({"BTNR1", "PILL"})) return modern ? (in_vehicle ? south : l2) : r1;
    if (is({"LOCKON", "LOCKONCENTRE", "LOCKONLEFT", "LOCKONRIGHT", "SHOOTCAM"})) return (modern && !in_vehicle) ? l2 : r1;
    if (is({"PREVWEAPON", "NEXTWEAPON", "LEFT", "RIGHT"})) return dpad;
    if (is({"BTNL2"})) return (modern && in_vehicle) ? l1 : (modern ? std::string("R3") : l2);
    if (is({"BTNR2"})) return (modern && in_vehicle) ? r1 : (modern ? std::string("R3") : r2);
    if (is({"BTNLEFTSTICK", "LANALOG", "LSTICK", "TANKLEFT", "TANKRIGHT", "GO_FORWARD", "GO_BACK", "GO_LEFT", "GO_RIGHT"}))
        return ps ? std::string("L") : std::string("LS");
    if (is({"BTNRIGHTSTICK", "RANALOG", "RSTICK"})) return ps ? std::string("R") : std::string("RS");
    if (is({"BTNDLEFT", "DPADLEFT", "BTNDRIGHT", "DPADRIGHT"})) return dpad;
    if (is({"BTNDDOWN", "DPADDOWN"})) return (!ctx.in_menu && in_vehicle) ? std::string("L3") : dpad;
    if (is({"BTNDUP", "DPADUP", "DPAD", "BTNDPAD"})) return dpad;
    return key;
}

} // namespace lcs::input
