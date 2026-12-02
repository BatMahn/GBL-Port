/* shim_combat.c - the port's combat.c with its statics reachable, for tools/audit/simdiff.py (ctypes) */
#include "../../src/combat.c"

size_t shim_unit_size(void) { return sizeof(combat_unit); }
combat_unit *shim_unit_new(void) { combat_unit *u = calloc(1, sizeof *u); return u; }
void shim_unit_free(combat_unit *u) { free(u); }

int shim_group_trigger(const int *ids, int *states, int count, int selection)
{
    combat_unit u = {.weapon_count = count, .ai_sel = selection, .group_fire = 1, .ai_trigger = 1};
    for (int i = 0; i < count; i++) {
        u.weapons[i].weapon = ids[i];
        u.weapons[i].state = states[i];
    }
    combat_ai_trigger(&u);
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
    combat_tick(u, (float)h->ticks / COMBAT_TICKS_PER_S, h->ticks);
    h->heat = u->heat;
    h->shutdown = u->shutdown; h->pending = u->shutdown_pending; h->override = u->override;
    h->latch = u->alarm_latch; h->warn_latch = u->warn_latch;
    h->destroyed = u->destroyed || u->cook_msg;   /* BlowAmmo ran: the death, or (invulnerable) its message alone */
    h->msg_warn = u->heat_warning; h->msg_seq = u->seq_alarm; h->msg_down = u->auto_shutdown; h->restarted = u->restarted;
    h->seq_ticks = u->seq_ticks;
}
void shim_set_seq(combat_unit *u, float t) { u->seq_ticks = t; }
void shim_set_planet(float g, int temp) { combat_planet p = {g, temp, 100000.0f, 0}; combat_set_planet(&p); }
void shim_fall(int32_t velocity, int32_t gravity, int32_t ticks, int32_t *out)
{
    out[0] = fall_distance(velocity, gravity, ticks, &out[1]);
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
    combat_tick(&u, (float)ticks / COMBAT_TICKS_PER_S, ticks);
    return u.destroyed || u.cook_msg;
}
/* collision damage: armour taken from each location (out[8]) for a collide() at the given speed / normal / bearing */
void shim_collide(float speed, float ny, float rel, int other_tons, int own_tons, float out[8])
{
    combat_unit u; int l; unsigned rng = 1;
    memset(&u, 0, sizeof u);
    for (l = 0; l < 8; l++) { u.armor[l] = 1000.0f; u.rear[l] = 1000.0f; u.internal[l] = 1000.0f; }
    u.tons = own_tons;
    collide(&u, speed, ny, rel, other_tons, 0, &rng);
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
    combat_tick(&u, (float)ticks / COMBAT_TICKS_PER_S, ticks);
    return u.destroyed || u.cook_msg;
}
