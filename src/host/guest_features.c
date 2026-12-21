#include "guest_features.h"

#include "ce_gameplay.h"
#include "console_cheats.h"
#include "endgame.h"
#include "guest_abi.h"
#include "host_policy.h"
#include "level_actions.h"
#include "custom_level_guide.h"
#include "scene_options.h"

void guest_features_configure(const jpt_config_t* cfg) {
    endgame_configure();
    engine_world_detail_set(cfg->world_detail);
    ce_gameplay_configure(cfg->dual_stow, cfg->world_detail);
    active_ai_configure(cfg->active_ai_enhanced);
    patch117_configure(cfg->official_patch_117);
    patch117_player_configure(cfg->official_patch_117);
    patch117_physics_configure(cfg->official_patch_117);
    widescreen_set_fov(cfg->fov);
    skip_intro_configure(cfg->skip_intro);
    scene_options_configure(cfg->fog_enabled, cfg->shadows_enabled);
    script_engine_configure(cfg->script_user_vk);
}

void guest_features_install(void) {
    geometry_guest_install();
    physics_fixes_install();
    ai_vocals_install();
    scene_scripts_install();
    level_actions_install();
    script_engine_install();
    level_guide_install();
    ce_gameplay_install();
    active_ai_install();
    ce_particles_install();
    console_cheats_install();
    patch117_install();
    patch117_player_install();
    patch117_physics_install();
}

void guest_features_stop(void) {
    ai_activities_summary();
    ai_activities_reset();
    ce_particles_summary();
    geometry_guest_summary();
    patch117_configure(0);
    patch117_player_configure(0);
    patch117_physics_configure(0);
    skip_intro_configure(0);
}

void guest_features_step(void) {
    ce_gameplay_step();
    level_actions_step();
    widescreen_apply_fov();
    scene_options_step();
}
