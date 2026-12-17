/* shim_combat.c - the port's combat.c with its statics reachable, for tools/audit/simdiff.py (ctypes) */
#include "../../src/combat.c"

size_t shim_unit_size(void) { return sizeof(combat_unit); }
combat_unit *shim_unit_new(void) { combat_unit *u = calloc(1, sizeof *u); return u; }
void shim_unit_free(combat_unit *u) { free(u); }

int shim_group_trigger(const int *ids, int *states, int count, int selection, uint32_t *starts)
{
    combat_unit u = {.weapon_count = count, .ai_sel = selection, .group_fire = 1, .ai_trigger = 1};
    for (int i = 0; i < count; i++) {
        u.weapons[i].weapon = ids[i];
        u.weapons[i].state = states[i];
    }
    starts[0] = combat_ai_trigger(&u);
    starts[1] = combat_ai_trigger(&u);
    for (int i = 0; i < count; i++) states[i] = u.weapons[i].state;
    return u.ai_sel;
}

/* heat: one frame - `add` heat (16.16) arrives, `ticks` whole ticks pass (the DOS frame) */
typedef struct {
    int heat16, sink16, ticks, add16;
    int shutdown, pending, override, latch, warn_latch, destroyed;
    int msg_warn, msg_seq, msg_down, restarted;
    float seq_ticks, heat;
} shim_heat;
void shim_heat_setup2(combat_unit *u, int sink16, int human, int seed, int invulnerable);
void shim_heat_setup(combat_unit *u, int sink16, int human, int seed)
{
    shim_heat_setup2(u, sink16, human, seed, 0);
}
void shim_heat_setup2(combat_unit *u, int sink16, int human, int seed, int invulnerable)
{
    memset(u, 0, sizeof *u);
    u->invulnerable = invulnerable;
    u->sink_per_tick = (float)sink16 / 65536.0f;
    u->human = human;
    u->rng = (unsigned)seed;
    u->hold_fire_above = human ? 0 : 65;
}
void shim_heat_frame(combat_unit *u, shim_heat *h)
{
    u->heat += (float)h->add16 / 65536.0f;
    u->override = h->override;
    combat_tick(u, h->ticks);
    h->heat = u->heat;
    h->shutdown = u->shutdown; h->pending = u->shutdown_pending; h->override = u->override;
    h->latch = u->alarm_latch; h->warn_latch = u->warn_latch;
    h->destroyed = u->destroyed || u->cook_msg;   /* BlowAmmo ran: the death, or (invulnerable) its message alone */
    h->msg_warn = u->heat_warning; h->msg_seq = u->seq_alarm; h->msg_down = u->auto_shutdown; h->restarted = u->restarted;
    h->seq_ticks = u->seq_ticks;
}
void shim_set_seq(combat_unit *u, float t) { u->seq_ticks = t; }

void shim_movement_heat(int throttle, int sink, int heat, int input, int ticks, int shutdown, int result[2])
{
    combat_unit unit = {.throttle_frac = (float)throttle / 1024.0f, .sink_per_tick = (float)sink / 65536.0f,
                         .heat = (float)(heat + input) / 65536.0f, .heat_mark = (float)heat / 65536.0f,
                         .shutdown = shutdown};
    combat_tick(&unit, ticks);
    result[0] = (int)lrintf(unit.heat * 65536.0f);
    result[1] = (int)lrintf(unit.dhdt_net * 65536.0f);
}

void shim_set_planet(float g, int temp) { combat_planet p = {g, temp, 100000.0f, 0}; combat_set_planet(&p); }
void shim_fall(int32_t velocity, int32_t gravity, int32_t ticks, int32_t *out)
{
    out[0] = vertical_distance(velocity, -gravity, ticks, &out[1]);
}
int32_t shim_landing_impact(int32_t velocity) { return landing_impact_damage(velocity); }

void shim_landing_contact(int32_t velocity, int32_t ticks, int32_t clearance, int32_t out[4])
{
    int32_t end_velocity;
    const int32_t distance = vertical_distance(velocity, -1940, ticks, &end_velocity);
    combat_unit unit = {.y = (float)(clearance - distance), .vy = (float)velocity / 65536.0f,
                        .no_collision_damage = 1};
    combat_set_planet(&(combat_planet){1.0f, 0, 100000.0f, 0});
    out[3] = !combat_jets(&unit, 0, (float)ticks / COMBAT_TICKS_PER_S, ticks, &unit.rng);
    out[0] = (int32_t)unit.y;
    out[1] = (int32_t)lrintf(unit.vy * 65536.0f);
    out[2] = (int32_t)lrintf(unit.landed_vy * 65536.0f);
}

void shim_jet_lift(int32_t velocity, int32_t gravity, int32_t thrust, int32_t damping, int directional,
                   int32_t ticks, int32_t *out)
{
    const int32_t acceleration = jet_acceleration(velocity, gravity, thrust, damping, directional);
    out[0] = vertical_distance(velocity, acceleration, ticks, &out[1]);
}

void shim_jet_burn(int fuel, int jets, int infinite, int ticks, int out[4])
{
    combat_unit unit = {.jets = jets, .jet_fuel = (float)fuel, .inf_jets = infinite, .ground = -10000.0f};
    const float dt = ((float)ticks - (ticks > 0 ? 0.25f : 0.0f)) / COMBAT_TICKS_PER_S;
    out[0] = combat_jets_firing(&unit, 1, dt, ticks);
    combat_jets(&unit, 1, dt, ticks, &unit.rng);
    out[1] = unit.jet_on;
    out[2] = (int)unit.jet_fuel;
    out[3] = (int32_t)lrintf(unit.heat_input * 65536.0f);
}

int shim_jet_refill(int fuel, int ticks, int frames)
{
    combat_unit unit = {.jets = 2, .jet_fuel = (float)fuel};
    const float dt = (float)ticks / COMBAT_TICKS_PER_S;
    for (int i = 0; i < frames; i++) combat_jets(&unit, 0, dt, ticks, &unit.rng);
    return (int)unit.jet_fuel;
}

float shim_sink_ai(int heat_sinking) { mek_def d; (void)d; return (float)heat_sinking *
    (g_planet.temperature < -30 ? 0.00152587890625f : g_planet.temperature > 50 ? 0.0006866455078125f : 0.000762939453125f); }
int shim_sink_rate(int player, int difficulty, int temperature) { return combat_sink_rate(player, difficulty, temperature); }
float shim_unit_sink(int heat_sinking, int player, int difficulty, int temperature)
{
    /* combat_init's rate, then the player's difficulty, as msim sets them up */
    combat_unit u; combat_planet p = {1.0f, temperature, 100000.0f, 0};
    combat_set_planet(&p);
    memset(&u, 0, sizeof u);
    u.sink_temp = temperature;   /* a unit built after the PLNT chunk (combat_set_load_temperature) */
    u.sink_per_tick = (float)heat_sinking * (float)combat_sink_rate(0, 1, temperature) / 65536.0f;
    if (player) combat_set_player_difficulty(&u, difficulty);
    return u.sink_per_tick;
}
int shim_override_frame(int ticks, unsigned seed, int invulnerable)
{
    combat_unit u;
    memset(&u, 0, sizeof u);
    u.human = 1; u.rng = (unsigned)seed; u.override = 1; u.shutdown_pending = 1;
    u.invulnerable = invulnerable;
    u.heat = u.heat_mark = 105.0f;
    combat_tick(&u, ticks);
    return u.destroyed || u.cook_msg;
}
int shim_volley_clock(int elapsed, int ticks, int ammo)
{
    combat_unit unit = {.weapon_count = 1};
    unit.weapons[0] = (combat_weapon){.weapon = 32, .state = CW_FIRING, .shots = 2, .ammo = ammo, .t = (float)elapsed};
    combat_tick(&unit, ticks);
    return combat_next_projectile(&unit) >= 0;
}

int shim_offline_weapon_latch(int status, int state, int latch, int single, int group, int *weapon_state)
{
    combat_unit unit = {.weapon_count = 1, .human = 1, .shutdown = status == 1, .offline = status == 2,
                        .fire_latch = (unsigned)latch, .fire_held = (unsigned)single, .fire_group_held = group};
    unit.weapons[0] = (combat_weapon){.weapon = 2, .state = state, .ammo = 20, .shots = 2};
    combat_weapon_tick(&unit, 6);
    *weapon_state = unit.weapons[0].state;
    return unit.fire_latch;
}

void shim_missing_weapon_mount(int index, int ticks, int ammo, int result[5])
{
    combat_unit unit = {.weapon_count = 1, .ai_trigger = 1, .check_weapon_mounts = 1};
    combat_weapon *weapon = &unit.weapons[0];
    *weapon = (combat_weapon){.weapon = index, .state = CW_READY, .ammo = ammo, .mount_slot = 2};
    combat_ai_trigger(&unit);
    combat_tick(&unit, ticks);
    result[0] = weapon->state;
    result[1] = weapon->shots;
    result[2] = weapon->ammo;
    result[3] = unit.ai_latch;
    result[4] = weapon->pulses_due;
}

void shim_pulse_repeat(int state, int elapsed, int count, int selected, int single, int group,
                       int ticks, int result[4])
{
    combat_unit unit = {.weapon_count = 1, .ai_sel = selected, .fire_held = (unsigned)single,
                        .fire_group_held = group};
    combat_weapon *weapon = &unit.weapons[0];
    *weapon = (combat_weapon){.weapon = 26, .state = state, .shots = count, .ammo = -1, .t = (float)elapsed};
    combat_tick(&unit, ticks);
    result[0] = weapon->state;
    result[1] = (int)weapon->t;
    result[2] = weapon->shots;
    result[3] = weapon->pulses_due;
}

void shim_player_trigger(const int *frames, int frame_count, int initial_elapsed, int *result)
{
    combat_unit unit = {.weapon_count = 2, .human = 1, .internal = {100}};
    unit.weapons[0] = (combat_weapon){.weapon = 2, .state = CW_RECYCLE, .ammo = 100, .t = (float)initial_elapsed};
    unit.weapons[1] = (combat_weapon){.weapon = 2, .state = CW_READY, .ammo = 100};
    for (int i = 0; i < frame_count; i++, frames += 4, result += 6) {
        const int selected = frames[0], single = frames[1], group = frames[2], ticks = frames[3];
        unit.ai_sel = selected;
        unit.fire_held = group ? 3u : single ? 1u << selected : 0;
        unit.fire_group_held = group;
        unit.lock_target = 12;
        combat_trigger_mask(&unit, 0.0f, unit.fire_held);
        combat_tick(&unit, ticks);
        for (int slot = 0; slot < 2; slot++) {
            combat_weapon *weapon = &unit.weapons[slot];
            result[slot * 3] = weapon->state;
            result[slot * 3 + 1] = weapon->shots;
            result[slot * 3 + 2] = weapon->state == CW_FIRING ? weapon->homing + 1 : 0;
        }
        while (combat_next_projectile(&unit) >= 0) {}
    }
}

int shim_pulse_effects(const int *slots, int ticks, int result[3])
{
    combat_unit unit = {.weapon_count = 2};
    for (int i = 0; i < 2; i++, slots += 4) {
        unit.weapons[i] = (combat_weapon){.weapon = slots[0], .state = CW_FIRING, .t = (float)slots[1],
                                         .shots = slots[2], .ammo = slots[3]};
    }
    combat_tick(&unit, ticks);
    int weapon, sound_count = 0;
    unsigned effects;
    result[0] = result[1] = result[2] = 0;
    while ((weapon = combat_next_projectile_h(&unit, NULL, NULL, NULL, &effects, NULL)) >= 0) {
        if (effects & COMBAT_PULSE_FLASH) result[0]++;
        if (effects & COMBAT_PULSE_SOUND) result[1 + sound_count++] = combat_weapon_sound(weapon);
    }
    return sound_count;
}
/* collision damage: armour taken from each location (out[8]) for a collide() at the given speed / normal / bearing */
void shim_collide(float speed, const float normal[3], double facing, int other_tons, int own_tons, float out[8])
{
    combat_unit u; int l; unsigned rng = 1;
    memset(&u, 0, sizeof u);
    for (l = 0; l < 8; l++) { u.armor[l] = 1000.0f; u.rear[l] = 1000.0f; u.internal[l] = 1000.0f; }
    u.tons = own_tons;
    collide(&u, speed, normal, facing, other_tons, 0, &rng);
    for (l = 0; l < 8; l++) out[l] = 1000.0f - u.armor[l];
}
/* shut down above 100: one frame of `ticks` with `since` ticks since the shutdown; returns 1 if BlowAmmo ran (the death
 * or, for an invulnerable player, its message) */
int shim_shutdown_blow(int invulnerable, int human, float heat, float since, int ticks)
{
    combat_unit u;
    memset(&u, 0, sizeof u);
    u.human = human; u.invulnerable = invulnerable; u.rng = 1;
    u.shutdown = 1; u.shutdown_pending = 1; u.seq_ticks = since; u.heat = u.heat_mark = heat;
    combat_tick(&u, ticks);
    return u.destroyed || u.cook_msg;
}
