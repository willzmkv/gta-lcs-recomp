#pragma once

#include "input/pc_controls.h"

#include <initializer_list>
#include <string>

namespace lcs::input {

struct KbPromptContext {
    bool in_menu = false;
    bool in_vehicle = false;
};

// Pure resolution of a normalized GXT button token (uppercase, no spaces) to a PC keyboard/mouse
// prompt label matching PCControls::resolve_btn_mask() / sync_continuous() / on_mouse_wheel().
template <typename VkNameFn>
inline std::string resolve_kb_prompt_token(const KeybindSet& b,
                                           const std::string& key,
                                           const KbPromptContext& ctx,
                                           VkNameFn&& vk_name) {
    auto is = [&](std::initializer_list<const char*> xs) {
        for (const char* x : xs) if (key == x) return true;
        return false;
    };
    const bool menu = ctx.in_menu;
    const bool veh = ctx.in_vehicle;

    if (is({"ACCEL", "DRIVE", "VEHICLE_ACCELERATE"})) return vk_name(b.move_forward);
    if (is({"BRAKE", "VEHICLE_BRAKE"})) return vk_name(b.move_backward);
    if (is({"HANDBRAKE", "VEHICLE_HANDBRAKE"})) return vk_name(b.jump);
    if (is({"BTNA", "BTNALARGE", "CROSS"})) return vk_name(menu ? b.menu_enter : (veh ? b.move_forward : b.sprint));
    if (is({"BTNB", "BTNBLARGE", "CIRCLE"})) return vk_name(menu ? b.menu_back : b.fire);
    if (is({"BTNX", "BTNXLARGE", "SQUARE"})) return vk_name(veh ? b.move_backward : b.jump);
    if (is({"BTNY", "BTNYLARGE", "TRIANGLE", "CAR", "BOATIN", "EXIT", "DOOR", "GETINCAR", "GETONBIKE", "EXITVEH"}))
        return vk_name(b.enter_vehicle);
    if (is({"FIRE", "ATTACK", "PUNCH", "THROW", "HOSE", "PEDFIRE", "PED_FIREWEAPON", "EXPLOSION", "SHOOTCAM"}))
        return vk_name(b.fire);
    if (is({"SPRINT", "PED_SPRINT"})) return vk_name(b.sprint);
    if (is({"JUMP", "PED_JUMPING"})) return vk_name(b.jump);
    // L3 is Horn in a vehicle (matching gamepad L3 -> horn), and crouches on foot.
    if (is({"BTNL3", "L3"})) return vk_name(veh ? b.horn : b.crouch);
    if (is({"CROUCH"})) return vk_name(b.crouch);
    if (is({"BTNR3", "R3", "LOOKBEHIND"})) return vk_name(b.look_behind);
    if (is({"HORN", "SIREN", "VEHICLE_HORN"})) return vk_name(b.horn);
    // L1: in a vehicle the horn raises it too (taxi, vigilante, fire, ambulance sub-missions).
    if (is({"BTNL1", "SUBMISSIONS", "PHONE", "BUY", "SWAP"})) return vk_name(veh ? b.horn : b.sub_mission);
    if (is({"CAMERA"})) return vk_name(b.camera_mode);
    if (is({"BTNR1", "PILL"})) return vk_name(veh ? b.jump : b.aim);
    if (is({"LOCKON", "LOCKONCENTRE", "LOCKONLEFT", "LOCKONRIGHT"})) return vk_name(b.aim);
    if (is({"PREVWEAPON", "NEXTWEAPON"})) return "SCROLL";
    if (is({"BTNL2", "LEFT"})) return vk_name(veh ? b.look_left : (key == "LEFT" ? b.prev_weapon : b.look_behind));
    if (is({"BTNR2", "RIGHT"})) return vk_name(veh ? b.look_right : (key == "RIGHT" ? b.next_weapon : b.look_behind));
    if (is({"GO_FORWARD"})) return vk_name(b.move_forward);
    if (is({"GO_BACK"})) return vk_name(b.move_backward);
    if (is({"GO_LEFT", "TANKLEFT"})) return vk_name(b.move_left);
    if (is({"GO_RIGHT", "TANKRIGHT"})) return vk_name(b.move_right);
    if (is({"BTNLEFTSTICK", "LANALOG", "LSTICK"})) return "WASD";
    if (is({"BTNRIGHTSTICK", "RANALOG", "RSTICK"})) return "MOUSE";
    // D-pad: in menus navigates with menu_up/down/left/right; in gameplay up/down zoom scope (wheel),
    // down is horn in a vehicle, left/right switch weapons on foot or radio in a vehicle.
    if (is({"BTNDDOWN", "DPADDOWN"})) return menu ? vk_name(b.menu_down) : (veh ? vk_name(b.horn) : std::string("SCROLL"));
    if (is({"BTNDUP", "DPADUP"})) return menu ? vk_name(b.menu_up) : std::string("SCROLL");
    if (is({"DPAD", "BTNDPAD"})) return "SCROLL";
    if (is({"BTNDLEFT", "DPADLEFT"})) return menu ? vk_name(b.menu_left) : (veh ? std::string("SCROLL") : vk_name(b.prev_weapon));
    if (is({"BTNDRIGHT", "DPADRIGHT"})) return menu ? vk_name(b.menu_right) : vk_name(veh ? b.radio_next : b.next_weapon);
    return key;
}

} // namespace lcs::input
