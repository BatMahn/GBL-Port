#include "development.h"
/* combat.c - see combat.h (what is from the game and what is assumed is listed there). */
#include "combat.h"
#include "dos_trig.h"

#include <math.h>
#include "simmath.h"   /* (atan2f the same on every build) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wtable.h"
/* the weapon table (wtable.h: GBL's 35) */
#define WT (sim_wtab())
#define WN (sim_wcount())

static unsigned rnd(unsigned *s) { *s = *s * 1103515245u + 12345u; return (*s >> 16) & 0x7FFF; }
static float frand(unsigned *s) { return (float)rnd(s) / 32768.0f; }

static combat_planet g_planet = {1.0f, 0, 100000.0f, 0};

void combat_set_planet(const combat_planet *p) { g_planet = *p; if (g_planet.jet_damping <= 0) g_planet.jet_damping = 100000.0f; }
/* the temperature the loader's heat-sink tiers see for the units built next (GBL DAT_000a5bf8: 25 until the mission's
 * PLNT chunk is read, the planet's after; see bwd_after_planet) */
static int g_load_temp = COMBAT_TEMP_BEFORE_PLANET;
void combat_set_load_temperature(int t) { g_load_temp = t; }
static int g_auto_eject;   /* DAT_1024bfbc */
void combat_set_auto_eject(int on) { g_auto_eject = on != 0; }
int  combat_auto_eject(void) { return g_auto_eject; }

static unsigned unit_roll(const combat_unit *u, unsigned *fallback, unsigned limit)
{
    return u->roll ? u->roll(u->context, limit) : rnd(fallback) % limit;
}

static float range_cm(int w) { return (float)WT[w].range; }   /* table +0x40 */

/* The loadout rating (DOS 0x4cf20 -> object +0x14c; 3Dfx 0x10041c80 -> +0x150, called by 0x10041410 on the MEK
 * record): a 16-bit sum (wrapping), starting at the tonnage. For each of the 8 locations in turn: every
 * critical-slot id above 5000 counts in the band of the highest threshold below it (5000, 5050, .. 5900 in steps of
 * 50; 6000, 7000, 8000, 9000; table DOS 0x4c6d0 / 3Dfx built on the stack, same values); the running band counts
 * (never reset between locations) then add, for bands 0..20, count x mult x tonnage (mult >= 0) or count x -mult
 * (mult < 0); plus the running total of those slots (doubled once band 21, > 8000, has one), the running sum of
 * (armour + rear) x slot count, and the structure. Then, for the first item_count (at most 10) items, the short
 * table DOS 0x9eb2c / 3Dfx 0x10259f60 [id / 100]. The DOS rule is kept: the 3Dfx DLL reads the MEK's integer armour
 * and structure with flds before converting them (fildl after the call), so there those two terms are 0. */
static const short rating_mult[21] = { 1, 1, -60, -60, -50, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 0, 2, 3, 2, 1, 1 };
static const short rating_weapon[32] = {   /* 0x10259f60 */
    183, 137, 91, 46, 51, 34, 17, 74, 49, 25, 2, 228, 42, 82, 123, 157,
    74, 144, 247, 329, 4, 228, 166, 51, 21, 177, 74, 16, 50, 40, 0, 0 };
static int rating_band_min(int b) { return b <= 18 ? 5000 + 50 * b : 6000 + 1000 * (b - 19); }
uint16_t combat_mek_rating(const mek_def *d)
{
    int count[23] = {0}, total = 0, l, k, b, n;
    int32_t armor_sum = 0;
    int16_t r = (int16_t)d->tonnage, tons = (int16_t)d->tonnage;
    for (l = 0; l < MEK_LOC_COUNT; l++) {
        const mek_loc *L = &d->loc[l];
        int16_t nslots = (int16_t)L->slot_count;
        if (nslots > 0) {
            armor_sum += (int32_t)(L->armor + L->rear_armor) * nslots;
            for (k = 0; k < nslots && k < MEK_SLOTS; k++)
                for (b = 22; b >= 0; b--)
                    if (rating_band_min(b) < (int)L->slots[k]) { count[b]++; total++; break; }
        }
        for (b = 20; b >= 0; b--)
            if (count[b]) r = (int16_t)(rating_mult[b] < 0 ? r - rating_mult[b] * count[b] : r + rating_mult[b] * count[b] * tons);
        r = (int16_t)(r + (count[21] ? total * 2 : total));
        r = (int16_t)(r + (int16_t)armor_sum + (int16_t)L->internal);
    }
    n = d->item_count < 10 ? d->item_count : 10;
    for (k = 0; k < n; k++) {
        unsigned idx = d->items[k].id / 100;
        r = (int16_t)(r + (idx < 32 ? rating_weapon[idx] : 0));
    }
    return (uint16_t)r;
}

int combat_init(combat_unit *u, prj_archive *a, const char *loadout)
{
    mek_def d;
    int i, l, k, j;
    memset(u, 0, sizeof *u);
    snprintf(u->loadout, sizeof u->loadout, "%s", loadout);
    u->speed_gain = 1.0f;
    u->rng = 0x9E3779B9u;
    u->armor_mult = 1.0f;
    u->lock_target = -2;
    if (mek_load(a, loadout, &d, MEK_LOOSE_OR_ARCHIVE) != 0) return -1;
    if (mw2_development_env("MW2_DEBUG_LOADOUT")) fprintf(stderr, "loadout %s: %d items, %d ammo bins, '%s'\n", loadout, d.item_count, d.link_count, d.config_name);
    /* engine 0x10041410: the MEK locations copied as they are (armour, rear, structure made floats; the item
     * list and its count +0x24 kept) */
    for (l = 0; l < MEK_LOC_COUNT; l++) {
        u->armor[l] = (float)d.loc[l].armor;
        u->rear[l] = (float)d.loc[l].rear_armor;
        u->internal[l] = (float)d.loc[l].internal;
        u->armor_max[l] = (int)d.loc[l].armor;
        u->rear_max[l] = (int)d.loc[l].rear_armor;
        u->slot_count[l] = d.loc[l].slot_count <= MEK_SLOTS ? d.loc[l].slot_count : MEK_SLOTS;
        for (k = 0; k < MEK_SLOTS; k++) u->slots[l][k] = d.loc[l].slots[k];
    }
    /* heat sinking per tick (AI mechs / normal difficulty; the player's set again by combat_set_player_difficulty), at the
     * temperature in force when the unit is built (GBL 0x4dc98: DAT_000a5bf8, combat_set_load_temperature) */
    u->sink_temp = g_load_temp;
    u->sink_per_tick = (float)d.heat_sinking * (float)combat_sink_rate(0, 1, u->sink_temp) / 65536.0f;
    u->rating = combat_mek_rating(&d);
    u->tons = (int)d.tonnage;   /* controller +0xe4 (MEK +0x00): the head-hit ratio in 0x1000c1f0 */
    u->jets = (int)d.jump_mp;
    /* GBL 0x4de01 divides jump MP by walk MP in 16.16, then scales it. */
    const int64_t jet_ratio = d.walk_mp ? (int64_t)d.jump_mp * 65536 / d.walk_mp : 0;
    u->jet_ddy = (float)((jet_ratio * 0x1e50 + 32768) >> 16) / 65536.0f;
    u->jet_fuel = u->jets > 0 ? COMBAT_JET_FUEL_MAX : 0;
    /* engine 0x10041410: the first 10 items are the weapons; for each, in order, every ammo link naming it becomes a
     * bin (at most 25) of per_volley x ammo_per_ton rounds, and the weapon's count is the sum (-1: no ammunition) */
    for (i = 0; i < d.item_count && u->weapon_count < COMBAT_MAX_WEAPONS; i++) {   /* GBL 0x4d670: 14 */
        const mek_weapon *w = mek_weapon_for(d.items[i].id);
        combat_weapon *cw;
        int wi, loc = -1;
        if (!w) continue;
        wi = (int)(d.items[i].id / 100);   /* the weapon index (mek_weapon_for: the game's table) */
        /* GBL 0x4d670: every one of the first item_count (at most 14) items is a weapon slot, damage 0 or not (Inferno,
         * Flamer, NARC, AMS) */
        if (wi < 0 || wi >= WN) continue;
        for (l = 0; l < MEK_LOC_COUNT; l++)
            for (k = 0; k < MEK_SLOTS; k++)
                if (d.loc[l].slots[k] == d.items[i].id) { loc = l; l = MEK_LOC_COUNT; break; }
        cw = &u->weapons[u->weapon_count];
        cw->weapon = wi;
        cw->item = d.items[i].id;
        cw->ammo = WT[wi].ammo_per_ton != -1 ? 0 : -1;
        cw->location = loc < 0 ? MEK_CT : loc;
        /* GBL 0x4db6b uses the explicit POFO slot when present.
         * Leg weapons use the torso mounts because slots 6 and 7 are jet outlets. */
        const int mount = d.items[i].linked_id >= 0 ? d.items[i].linked_id :
                          loc == MEK_RL ? MEK_RT : loc == MEK_LL ? MEK_LT : loc < 0 ? MEK_HEAD : loc;
        cw->mount_slot = mount < MEK_LOC_COUNT ? mount : -1;
        cw->state = CW_READY;
        cw->homing = -2;
        cw->bin_first = u->bin_count;
        for (j = d.item_count; j < d.item_count + d.link_count && j < MEK_MAX_ITEMS; j++) {
            combat_bin *b;
            if (u->bin_count >= COMBAT_MAX_BINS) break;
            if (d.items[j].linked_id != (int32_t)cw->item) continue;
            b = &u->bins[u->bin_count++];
            b->id = d.items[j].id;
            b->weapon = u->weapon_count;
            b->rounds = (int)(short)(WT[wi].per_volley * WT[wi].ammo_per_ton);
            if (cw->ammo != -1) cw->ammo += b->rounds;
            cw->bin_n++;
        }
        u->weapon_count++;
    }
    return 0;
}

static int selectable(int w);
static void destroy_location(combat_unit *t, int loc);
static void crit_item(combat_unit *t, int loc, int idx, int silent);
static void cook_off(combat_unit *u);
/* GBL 0x25680 (the death): returns at once for the player with invulnerability on (MW2DIF +1, 0x25680's first test) -
 * reached here only by the heat's ammunition path (damage, 0x265e0, and collisions skip such a player before this) */
static void kill_unit(combat_unit *t) { if (!(t->human && t->invulnerable)) t->destroyed = 1; }

/* engine 0x10043cc0: one round leaves the weapon's count and its current bin (an empty bin moves the pointer on to
 * the next without taking a round); the count reaching 0 marks the weapon spent (state -1) and that projectile
 * still flies but adds no heat. Returns 0 then. Unlimited ammunition (Combat Variables +0) takes nothing. */
static int take_round(combat_unit *u, combat_weapon *cw)
{
    if (cw->ammo == -1 || u->unlimited_ammo) return 1;
    cw->ammo--;
    if (cw->bin_n > 0) {
        combat_bin *b = &u->bins[cw->bin_first + cw->bin_cur];
        if (b->rounds == 0) { if (cw->bin_cur + 1 < cw->bin_n) cw->bin_cur++; }
        else b->rounds--;
    }
    if (cw->ammo == 0) { cw->state = -1; return 0; }
    return 1;
}

/* GBL: the anti-missile system (fn0 0x54943 / fn1 0x54aa3 instead of the default fire 0x53823; +0x24 f14 = 0: no
 * projectile). Each `interval` while its volley (24 rounds) lasts, fn1 fires a burst of rand(5) + 1 rounds (no more than
 * the volley has left) off the ammunition - the bin's count takes one per burst (0x54aa3 as 0x53823) - and runs the
 * intercept pass (0x54bb0). The player with unlimited ammunition (MW2DIF +0) spends 2 a burst
 * and keeps the count. The count reaching 0: the slot is spent (-1) and the volley stops (fn1 returns 0); the message call
 * 0x42e40(10, 0) shows nothing (its suffix 0 returns at once) */
static int ams_weapon(int w) { const sim_weapon_gx *x = sim_wx(w); return x && !x->f14; }
int combat_weapon_is_ams(int w) { return ams_weapon(w); }
static int weapon_mounted(const combat_unit *u, const combat_weapon *cw)
{
    return !u->check_weapon_mounts ||
           ((unsigned)cw->mount_slot < MEK_LOC_COUNT && (u->weapon_mounts & (1u << cw->mount_slot)));
}

static void ams_release(combat_unit *u, combat_weapon *cw, const sim_weapon *sw)
{
    while (cw->state == CW_FIRING && cw->shots > 0 && cw->t >= (float)sw->interval) {
        int n = 2;
        if (cw->ammo == 0 || !weapon_mounted(u, cw)) { cw->shots = 0; break; }
        if (cw->ammo != -1 && !u->unlimited_ammo) {
            n = (int)unit_roll(u, &u->rng, 5) + 1;
            if (cw->shots - n < 0) n = cw->shots;
            cw->ammo -= n;
            if (cw->ammo < 0) cw->ammo = 0;
            if (cw->bin_n > 0) {
                combat_bin *b = &u->bins[cw->bin_first + cw->bin_cur];
                if (b->rounds == 0) { if (cw->bin_cur + 1 < cw->bin_n) cw->bin_cur++; }
                else b->rounds--;
            }
            if (cw->ammo == 0) cw->state = -1;
        }
        if (u->on_ams_burst) u->on_ams_burst(u->context, u, cw);
        if (cw->state < 0) { cw->shots = 0; break; }
        cw->t -= (float)sw->interval;
        cw->t10 = cw->t;
        cw->shots -= n;
        u->heat += combat_test_wheat[cw->weapon] > 0 ? combat_test_wheat[cw->weapon] : sw->heat;   /* TEST ONLY override */
    }
}

/* engine 0x100437a0, state 2: release every projectile due (`interval` ticks apart, the time carried over) */
static void release_due(combat_unit *u, combat_weapon *cw, int *first_sound)
{
    const sim_weapon *sw = &WT[cw->weapon];
    if (ams_weapon(cw->weapon)) { ams_release(u, cw, sw); return; }
    /* GBL 0x535df shares the first-pulse sound flag across the slots
     * visited this frame, even when an earlier slot is still waiting. */
    if (cw->shots == sw->per_volley) *first_sound = 1;
    while (cw->state == CW_FIRING && cw->shots > 0 && cw->t >= (float)sw->interval) {
        /* GBL 0x5383f and 0x537df abort the volley and clear the trigger latch
         * when the mount is missing, before taking ammunition or adding heat. */
        if (!weapon_mounted(u, cw)) {
            u->fire_latch = u->ai_latch = 0;
            cw->shots = 0;
            break;
        }
        if (cw->ammo == 0) {   /* GBL 0x53846 rejects an already-empty slot before taking a round. */
            cw->state = -1;
            cw->shots = 0;
            u->fire_latch = u->ai_latch = 0;
            break;
        }
        const int first = cw->shots == sw->per_volley;
        const int ok = take_round(u, cw);
        unsigned effects = 0;
        if (ok) {
            const int sound_flags = sim_wx(cw->weapon)->flags;
            effects = COMBAT_PULSE_FLASH | (first ? COMBAT_PULSE_FIRST : 0);
            if ((sound_flags & 2) || ((sound_flags & 1) && *first_sound)) {
                effects |= COMBAT_PULSE_SOUND;
                *first_sound = 0;
            }
        }
        /* 0x100437a0 calls the spawn (0x10043cc0) before it takes the interval off: the projectile's life is the
         * table's +0x4c less slot +0x10 as it stands - the volley timer before this frame's ticks for the first
         * release of the frame, the remainder after the last release for the next (DOS 0x52757: the same) */
        if (cw->pulses_due < 24) {
            cw->pulse_age[cw->pulses_due] = cw->t10;
            cw->pulse_fx[cw->pulses_due++] = (uint8_t)effects;
        }
        if (!ok) {
            /* The last round flies before the controller clears the latch. */
            u->fire_latch = u->ai_latch = 0;
            cw->shots = 0;
            break;
        }
        cw->t -= (float)sw->interval;
        cw->t10 = cw->t;
        cw->shots--;
        u->heat += combat_test_wheat[cw->weapon] > 0 ? combat_test_wheat[cw->weapon] : sw->heat;   /* TEST ONLY override */
        if (cw->shots == 0 && sw->repeat && (u->fire_held || u->fire_group_held)) {
            /* GBL 0x53788 checks all fire inputs when the last pulse leaves. */
            cw->state = CW_REPEAT;
            cw->shots = sw->per_volley;
            cw->t = 0;
            break;
        }
    }
}

/* GBL 0x53440 arms the slot for the release loop in the same controller pass. */
static void arm_volley(const combat_unit *u, combat_weapon *cw)
{
    cw->state = CW_FIRING;
    cw->shots = WT[cw->weapon].per_volley;
    cw->t = 0;
    cw->t10 = 0;   /* the trigger sets +0x10 = 0; the release loop adds this frame's ticks to it */
    cw->homing = u->lock_target;   /* 0x100437a0: slot +0x18 / +0x1c = the target if locked, at the trigger */
}

static void start_volley(combat_unit *u, combat_weapon *cw)
{
    arm_volley(u, cw);
    cw->t = u->last_ticks;
    int first_sound = 0;
    release_due(u, cw, &first_sound);
}

void combat_weapon_tick(combat_unit *u, int frame_ticks)
{
    const float ticks = (float)frame_ticks;
    int i, first_sound = 0;
    if (u->destroyed) return;
    u->last_ticks = ticks;
    /* GBL 0x53200 reads the trigger latch only in controller state 2. */
    if (!u->shutdown && !u->offline) u->fire_latch = u->fire_held || u->fire_group_held;
    for (i = 0; i < u->weapon_count; i++) {
        combat_weapon *cw = &u->weapons[i];
        const sim_weapon *sw = &WT[cw->weapon];
        if (cw->state < 0) continue;   /* destroyed by a critical hit, or out of ammunition */
        if (u->shutdown || u->offline) {
            /* the weapons' state machine (GBL 0x53200) runs only while the unit is up (state 2); every frame it is not
             * (starting up, shut down, powered down: 0x2840d) 0x531a0 puts a weapon that is firing or waiting to repeat
             * back to ready - the rest of a volley is lost, and a trigger held through a shutdown and the restart fires
             * nothing until it is pressed again (DOSBox: the heat falls to 0 after the restart with the trigger down).
             * The recycle wait is measured from its start time, so it runs on */
            if (cw->state == CW_FIRING || cw->state == CW_REPEAT) { cw->state = CW_READY; cw->shots = 0; cw->t = 0; }
            else { cw->t10 = cw->t; cw->t += ticks; }
            continue;
        }
        cw->t10 = cw->t;
        cw->t += ticks;
        if (cw->state == CW_RECYCLE && cw->t >= (float)sw->refire) { cw->state = CW_READY; cw->t = 0; }
        else if (cw->state == CW_REPEAT && cw->t >= (float)sw->refire) {
            /* GBL 0x53583 repeats the selected slot, or any slot with a group input held. */
            if (i == u->ai_sel || u->fire_group_held) {
                cw->state = CW_FIRING;
            } else cw->state = CW_READY;
            cw->t = 0;
        }
        else if (cw->state == CW_FIRING) {
            if (cw->shots < 1) { cw->state = CW_RECYCLE; cw->shots = 0; cw->t = 0; continue; }   /* the frame after the last */
            release_due(u, cw, &first_sound);
        }
    }
}

void combat_heat_tick(combat_unit *u, int frame_ticks)
{
    if (u->destroyed) return;
    const float ticks = (float)frame_ticks;
    float net;
    u->heat_warning = 0;
    u->cook_msg = 0;
    u->seq_alarm = 0;
    u->auto_shutdown = 0;
    u->restarted = 0;
    /* GBL 0x283f0 adds this once per controller pass. Throttle is in
     * 1024ths and heat dissipation is in 16.16. */
    if (!u->shutdown && u->throttle_frac > 0) {
        const int32_t throttle = (int32_t)lrintf(u->throttle_frac * 1024.0f);
        const int32_t sink = (int32_t)lrintf(u->sink_per_tick * 65536.0f);
        u->heat += (float)((int64_t)throttle * sink / 10240) / 65536.0f;
    }
    /* GBL 0x252b0 combines incoming heat with the stored heat here, after
     * the AI and weapon trigger logic have read the previous total. */
    u->heat += u->heat_input;
    u->heat_input = 0;
    /* Dissipation uses the whole frame clock. */
    u->dhdt_net = -u->sink_per_tick * ticks;
    if (u->no_heat) { u->heat = 0; u->heat_mark = 0; return; }   /* GBL 0x252fd clears heat and gain. */
    net = (u->heat - u->heat_mark) - u->sink_per_tick * (u->shutdown ? 2.0f : 1.0f) * ticks;   /* this frame's gain */
    u->dhdt_net += u->heat - u->heat_mark;   /* GBL 0x315c0: this frame's gain minus single-rate dissipation. */
    u->heat = u->heat_mark + net;
    if (u->heat < 0) u->heat = 0;
    u->seq_ticks += ticks;
    u->warn_ticks += ticks;
    /* GBL MW2.EXE 0x252b0 (base DOS 0x24f90 with the unit's fields 4 bytes on): the heat's whole part (16.16 >> 16)
     * against 0x64 / 0x50 / 0x41, one branch a frame in this order. Unlike the 3Dfx DLL a sequence starts at 81 whatever
     * the heat above it (a jump past 100 with flag 4 clear starts one, with message 3 and MECOVHW1 0xe9), and the 66
     * warning (message 0 and MECOVHW1) is reached at any heat from 66 up once flag 4 is set - not only 66-80 */
    {
        int h = (int)u->heat;
        if (u->shutdown_pending && !u->override && !u->shutdown && u->seq_ticks > 1092.0f) {   /* 0x253b7: > 0x444 */
            u->shutdown = 1;
            u->seq_ticks = 0;
            u->auto_shutdown = 1;          /* message 0xd "Shutting down", nothing else that frame */
        } else if (h > 100 && u->override) {
            /* GBL 0x25430 rolls once per frame using its whole clock ticks. */
            if (!u->invulnerable && frame_ticks > 0) {
                if (unit_roll(u, &u->rng, 500u * (unsigned)frame_ticks) == 0) {
                    cook_off(u);
                    if (u->destroyed) u->down_in_update = 1;
                }
            }
        } else if (h > 100 && u->shutdown) {
            /* shut down above 100 for more than 0x71c ticks since the shutdown: BlowAmmo (0x251e0) every frame. No
             * invulnerability test on this path (0x25470..0x25496): an invulnerable player's ammunition blows and takes
             * its criticals too, only the death (0x25680) is refused. DOSBox NEWCSCN1, "kent", group fire held: shut down
             * 8.4 s after the trigger, "Critical hit" and "Internal ammo explosion detected" 10 s later, the right side's
             * weapons gone, the 'Mech alive and restarting ~22 s after the shutdown */
            if (u->seq_ticks > 1820.0f) { cook_off(u); if (u->destroyed) u->down_in_update = 1; }
        } else if (h > 80 && !u->shutdown_pending) {
            u->shutdown_pending = 1; u->seq_ticks = 0;
            if (!u->alarm_latch) { u->alarm_latch = 1; u->seq_alarm = 1; }   /* latch +0x111 bit 0x10 */
        } else if (h > 65) {
            if (!u->warn_latch && net > 0) { u->warn_latch = 1; u->warn_ticks = 0; u->heat_warning = 1; }   /* DAT_000a6670 */
        } else if (!u->shutdown_pending) {
            if (u->warn_latch && u->warn_ticks > 728.0f) u->warn_latch = 0;   /* 0x2d8 */
            u->alarm_latch = 0;
        } else {
            /* restart 0x2d8 ticks after the shutdown (flag 4 cleared only here or by an override cooling down). Any
             * shutdown counts, a SHUTDOWN_MECH one too: the engine has no separate manual state */
            if (u->shutdown && u->seq_ticks > 728.0f) { u->shutdown = 0; u->shutdown_pending = 0; u->restarted = 1; u->manual_down = 0; }
            if (u->override) { u->override = 0; u->shutdown_pending = 0; }
        }
    }
    u->heat_mark = u->heat;
}

void combat_tick(combat_unit *u, int frame_ticks)
{
    combat_weapon_tick(u, frame_ticks);
    combat_heat_tick(u, frame_ticks);
}

/* An overridden overheat blows ammunition (DOS 0x24ec0, "BlowAmmo"; the 3Dfx DLL's 0x10015e10 differs, see below):
 * the first entry, in a standing location, holding the item id of the unit's FIRST ammo bin record (bins +6) takes a
 * critical (0x25960: the bin explodes if it still has rounds); no such entry left (or no bins at all): the mech is
 * destroyed (0x25340). So the second roll at the latest - more if that ammunition fills several slots - kills it
 * (DOSBox: overridden at full heat, the Timber Wolf blew up seconds later). The 3Dfx DLL instead takes the first ammo
 * entry whose weapon still has rounds and destroys the mech only once none is left, which with several ammo slots
 * (and bins already spent) lets an overridden mech run hot for minutes. */
static void cook_off(combat_unit *u)
{
    int l, k;
    if (u->bin_count > 0) {
        for (l = 0; l < 8; l++) {
            if (u->loc_gone[l]) continue;
            for (k = 0; k < u->slot_count[l]; k++)
                if (u->slots[l][k] == u->bins[0].id) { crit_item(u, l + 1, k, 0); return; }
        }
        /* GBL 0x251e0 (0x2525d): no such entry - a computer-run unit, or the player with automatic ejection on, goes to
         * state 5 (ejected; a hostile atmosphere makes it 4 in 0x25680) before 0x25680. A unit with no bins at all
         * (+0x5c == 0, 0x251f1) skips this. The invulnerable player is set to state 5 too and 0x25680 then refuses the
         * death, leaving the controller in state 5 for good - not modelled: the port keeps that player as it is */
        if ((g_auto_eject || !u->human) && !(u->human && u->invulnerable)) u->ejected = g_planet.hostile ? 2 : 1;
    }
    /* the player: message 0 "Heat level critical" (0x25293: 0x42e40(eax = 0) - voice 64, no sound) before the death */
    if (u->human) u->cook_msg = 1;
    kill_unit(u);
}

/* engine location numbers 1-8 -> MEK index 0-7 (same order) */
static void destroy_location(combat_unit *t, int loc)   /* 1-8, engine 0x10016640 */
{
    int n;
    if (loc < 1 || loc > 8 || t->loc_gone[loc - 1]) return;
    t->loc_gone[loc - 1] = 1;
    t->internal[loc - 1] = 0;            /* only the structure is zeroed; the armour stays (display) */
    /* 0x10016600: every item in the list takes a silent critical (always entry 0: each one removes itself) */
    for (n = t->slot_count[loc - 1]; n > 0 && t->slot_count[loc - 1] > 0; n--) crit_item(t, loc, 0, 1);
    int fatal = loc == 1 || loc == 3;
    switch (loc) {
    case 2: destroy_location(t, 5); return;
    case 4: destroy_location(t, 6); return;
    case 5: case 6: break;
    case 3:
        destroy_location(t, 5); destroy_location(t, 2); destroy_location(t, 4); destroy_location(t, 6);
        destroy_location(t, 1);
        break;
    case 7: case 8:
        if (!t->immobile) {
            t->immobile = 1;
            t->speed_gain = 0;   /* first leg: c[0x2c] = 0 */
            break;
        }
        destroy_location(t, 1);
        destroy_location(t, 3);
        fatal = 1;
        break;
    default:
        break;
    }
    if (t->on_location_lost) t->on_location_lost(t->context, t, loc);
    if (fatal) kill_unit(t);   /* 0x25a90 -> 0x25680 */
}

/* engine 0x100167b0: entry `idx` of location `loc`'s item list takes a critical (silent: a location being destroyed);
 * the entry is then removed from the list */
/* GBL 0x335d0 rolls all of the player's instruments even without a cockpit view. */
static void damage_displays(combat_unit *u, unsigned chance)
{
    if (!u->human) return;
    uint32_t instruments = 0;
    for (int i = 0; i < COMBAT_INSTRUMENT_COUNT; i++)
        if (unit_roll(u, &u->rng, 10) < chance) instruments |= 1u << i;
    if (u->on_display_hit) u->on_display_hit(instruments);
}

static void crit_item(combat_unit *t, int loc, int idx, int silent)
{
    int i = loc - 1, k;
    if (loc < 1 || loc > 8) return;
    for (;;) {
        uint32_t id, cls, eq;
        if (idx < 0 || idx >= t->slot_count[i]) return;
        id = t->slots[i][idx];
        cls = id / 100;
        if (cls < 50) {                                       /* a weapon (or an empty entry): that instance is gone */
            for (k = 0; k < t->weapon_count; k++)
                if (t->weapons[k].item == id) {
                    if (!silent && t->human && t->weapons[k].state >= 0 && t->crit_said_n < 8) t->crit_said[t->crit_said_n++] = id;   /* 0x10016996 */
                    t->weapons[k].state = -1; t->weapons[k].shots = 0; t->weapons[k].pulses_due = 0; break;
                }
            break;
        }
        if (cls > 100) {                                      /* ammunition (LRM 20 ammo, 10001-10099, is not: 0x1001680a) */
            int b;
            for (b = 0; b < t->bin_count; b++) {
                combat_bin *bn = &t->bins[b];
                combat_weapon *cw;
                if (bn->id != id) continue;
                cw = &t->weapons[bn->weapon];
                if (cw->ammo < 1) break;                       /* the weapon has none left: nothing more happens */
                cw->ammo -= bn->rounds;                        /* its rounds leave the weapon */
                if (cw->ammo == 0) { cw->state = -1; cw->shots = 0; }
                if (!silent && bn->rounds != 0) {
                    /* the bin explodes: rounds x per-round damage (bin +10 = table +0x30) into this location's structure */
                    t->internal[i] -= (float)bn->rounds * WT[cw->weapon].damage;
                    if (mw2_development_env("MW2_DAMAGE_LOG"))   /* TEST ONLY */
                        fprintf(stderr, "damage ammo %s %s loc %d %.3f\n", t->human ? "player" : "ai", t->loadout, loc, (double)((float)bn->rounds * WT[cw->weapon].damage));
                    t->ammo_blown = 1;
                    t->ammo_boom_loc = loc;   /* 0x100167b0: explosion 7 at the location's node (msim) */
                    if (t->human) t->red_flash = 1;   /* 0x10016b11: the player's bin - DAT_1024cce0 (the red flash) */
                    if (t->internal[i] < 0) {
                        t->internal[i] = 0;
                        t->slots[i][idx] = 0;
                        destroy_location(t, loc);
                    }
                    if (g_auto_eject || !t->human) {
                        /* GBL 0x25cc0 (0x25fee): after the explosion's damage, a computer-run unit always - the player
                         * only with automatic ejection on (DAT_000a6660) - goes to state 5 and 0x25680: every AI 'Mech
                         * whose ammunition explodes is out (the 3D editions only with automatic ejection).
                         * automatic ejection (0x100167b0, after the explosion's damage): state 5, then 0x10016280.
                         * Already destroyed by this explosion: 0x10016280 returns at once and the unit stays in state
                         * 5 - out of action, no death sequence. Else breathable: the player keeps state 5 (ejected),
                         * an AI mech is set to state 4 (an ordinary death, its pilot counted as ejected); hostile
                         * atmosphere: state 4 (the player: end status 4). Invulnerable player: 0x10016280 returns. */
                        if (t->destroyed) t->intact_out = 1;
                        else if (!(t->human && t->invulnerable)) {
                            t->ejected = g_planet.hostile ? 2 : 1;
                            t->intact_out = t->human && !g_planet.hostile;
                            t->destroyed = 1;
                        }
                    }
                }
                bn->rounds = 0;
            }
            break;
        }
        eq = (id / 10) * 10;                                   /* equipment */
        if (!silent && t->human && t->crit_said_n < 8 &&      /* announced (0x100167b0): not MASC, the cockpit or endo / ferro */
            ((eq >= 5300 && eq <= 5900 && eq % 50 == 0 && eq != 5750) || eq == 7000 || (eq == 6000 && t->sink_per_tick != 0)))
            t->crit_said[t->crit_said_n++] = id;
        if (eq == 5500 || eq == 5550 || eq == 5600 || eq == 5650 || eq == 5800 || eq == 5850) {
            t->speed_gain -= 0.100006103515625f;               /* hip, leg actuators, gyro, engine */
            if (t->speed_gain < 0) t->speed_gain = 0;
            if (eq == 5800) { t->jet_fuel = -2; t->jet_ddy = 0; t->jets = 0; t->no_jump = 1; }   /* gyro: no jets */
        } else if (eq == 6000) {
            /* heat sink: 0.000763 less dissipation while it is positive (it can go below 0), else 0 */
            if (t->sink_per_tick > 0) t->sink_per_tick -= 0.000762939453125f; else t->sink_per_tick = 0;
        } else if (eq == 5750) kill_unit(t);                  /* cockpit (0x25cc0 -> 0x25680) */
        else if (eq == 5900) { if (g_planet.hostile) kill_unit(t); }   /* life support */
        else if (eq == 7000) {                                 /* jump jet */
            if (t->jets > 0) {
                const int32_t thrust = (int32_t)lrintf(t->jet_ddy * 65536.0f);
                t->jet_ddy = (float)(thrust - thrust / t->jets) / 65536.0f;  /* GBL 0x261ea */
                t->jets--;
            } else t->jet_ddy = 0;
            if (t->jets == 0) t->jet_fuel = -2;
        }
        else if (eq >= 5300 && eq <= 5450) {
            t->display_hits++;
            damage_displays(t, 2);
        } else if (eq == 5700) {
            t->display_hits5++;
            damage_displays(t, 5);
        }
        else if ((eq == 8000 || eq == 9000) && !silent) {      /* endo steel / ferro: another entry takes it, silently */
            idx = (int)unit_roll(t, &t->rng, (unsigned)t->slot_count[i]);
            silent = 1;
            continue;
        }
        if (fabsf(t->speed_gain) >= 1e-7f && t->speed_gain < 0.4f) t->speed_gain = 0.4f;   /* floor 0.4 (0x1001710b) */
        break;
    }
    if (t->slot_count[i] <= 0) return;                          /* already emptied (the location went with it) */
    for (k = idx; k < t->slot_count[i] - 1; k++) t->slots[i][k] = t->slots[i][k + 1];
    t->slots[i][k] = 0;
    t->slot_count[i]--;
}

static int hit_location(const combat_unit *t, unsigned *rng)
{
    float total = 0, r;
    int l;
    for (l = 0; l < 8; l++) total += t->hit_w[l];
    if (total <= 0) {
        static const float fallback[8] = {2, 14, 26, 14, 10, 10, 12, 12};   /* unknown geometry */
        int i;
        float ft = 0;
        for (i = 0; i < 8; i++) ft += fallback[i];
        r = frand(rng) * ft;
        for (i = 0; i < 8; i++) { if (r < fallback[i]) return i + 1; r -= fallback[i]; }
        return 3;
    }
    r = frand(rng) * total;
    for (l = 0; l < 8; l++) { if (r < t->hit_w[l]) return l + 1; r -= t->hit_w[l]; }
    return 3;
}

static void apply_damage_at(combat_unit *t, float dmg, int rear, int loc, unsigned *rng);

static void apply_damage(combat_unit *t, float dmg, int rear, unsigned *rng)
{
    apply_damage_at(t, dmg, rear, hit_location(t, rng), rng);
}

int combat_damage_live = 1;
float combat_test_wheat[64];   /* TEST ONLY */
const char *combat_damage_src = "weapon";   /* TEST ONLY: what the next damage is, for MW2_DAMAGE_LOG */
static void apply_damage_at(combat_unit *t, float dmg, int rear, int loc, unsigned *rng)
{
    int i, r, n;
    float *arm;
    static int dlog = -1;
    if (dlog < 0) dlog = mw2_development_env("MW2_DAMAGE_LOG") != NULL;
    if (dlog && combat_damage_live && !t->invulnerable && dmg > 1e-7f)   /* TEST ONLY: every damage, by source ("wreck": a destroyed unit) */
        fprintf(stderr, "damage %s %s %s loc %d%s %.3f\n", combat_damage_src, t->destroyed ? "wreck" : t->human ? "player" : "ai", t->loadout, loc, rear ? "r" : "", (double)dmg);
    /* engine 0x100171d0: nothing for an invulnerable player, damage of 1e-7 or less, or a location outside 1-8 - and
     * nothing at all before the player's first start-up is done (DAT_1024c570; DOSBox WHITSCN1 / PLUMSCN1: the dropped
     * player lands hard, MECMTNHD, the damage display stays blue) */
    if (!combat_damage_live || t->invulnerable || !(dmg > 1e-7f) || loc < 1 || loc > 8) return;
    /* a CT hit is spread over the three torsos: GBL MW2.EXE 0x26733..0x26762 rand(3): 0 -> 2, 1 -> 3, 2 -> 4 (the base
     * game's rand(2) -> 2 / 3 left the left torso untouched). DOSBox BASSSCN1, a Mad Dog walking at the Horned Owl:
     * the damage display shows the left, centre and right torsos hit alike (ref/AI_bw_14) */
    if (loc == 3) loc = 2 + (int)unit_roll(t, rng, 3);
    i = loc - 1;
    t->damage_taken += (int)dmg;
    arm = (rear && (loc == 2 || loc == 3 || loc == 4)) ? &t->rear[i] : &t->armor[i];
    *arm -= dmg;
    if (t->loc_gone[i]) {
        /* GBL 0x267c1 can still wear away armour left after a location's
         * structure fails. 0x25acf prevents destroying its components again. */
        *arm = fmaxf(0.0f, *arm);
        return;
    }
    if (*arm >= 1e-7f) return;
    /* 0x1001732e: the first time a location's armour is used up (flag 0x4000, front and rear share it) the player, up
     * (state 2), hears MECRDWA1 0xec */
    if (!(t->breach_latch & (1u << i))) { t->breach_latch |= 1u << i; if (t->human && !t->shutdown && !t->destroyed) t->breach_sound = 1; }
    /* breached (armour at or below 0): the rest into this location's structure */
    t->internal[i] += *arm;
    *arm = 0;
    /* 0x10017383: the player's head (1) or centre torso (3, after the CT remap) breached by a hit of more than 2 points,
     * not yet destroyed (state 4): the red flash (DAT_1024cce0) */
    if (t->human && (loc == 1 || loc == 3) && !t->destroyed && dmg > 2.0f) t->red_flash = 1;
    if (t->internal[i] < 1e-7f) { destroy_location(t, loc); return; }
    /* critical hits: rand(5) rolls (re-drawn each pass); rand(100) < 20 with items in the list is one: 12 destroys the
     * location, else rand(count) picks the entry */
    for (n = 0; n < (int)unit_roll(t, rng, 5); n++) {
        r = (int)unit_roll(t, rng, 100);
        if (r < 20 && t->slot_count[i] > 0) {
            if (r == 12) { destroy_location(t, loc); return; }
            crit_item(t, loc, (int)unit_roll(t, rng, (unsigned)t->slot_count[i]), 0);
            if (t->destroyed || t->loc_gone[i]) return;
        }
    }
}

int combat_fire(combat_unit *u, combat_unit *t, float distance, float rel_angle, unsigned *rng)
{
    int rear;
    while (rel_angle > 180.0f) rel_angle -= 360.0f;
    while (rel_angle < -180.0f) rel_angle += 360.0f;
    rear = rel_angle > -90.0f && rel_angle < 90.0f;
    int i, dealt = 0;
    if (u->destroyed || t->destroyed) return 0;
    for (i = 0; i < u->weapon_count; i++) {
        combat_weapon *cw = &u->weapons[i];
        const sim_weapon *sw = &WT[cw->weapon];
        float range = range_cm(cw->weapon), p;
        /* trigger */
        if (cw->state == CW_READY && !u->shutdown && u->internal[cw->location] > 0 && distance <= range &&
            !(u->hold_fire_above > 0 && u->heat > u->hold_fire_above)) {
            start_volley(u, cw);
        }
        /* projectiles released since the last call (assumed: instant hit, range-based odds) */
        p = 0.85f - 0.35f * (distance / range);
        if (distance > range) p = 0;
        while (cw->pulses_due > 0) {
            cw->pulses_due--;
            if (frand(rng) < p) {
                apply_damage(t, sw->damage, rear, rng);
                dealt += (int)(sw->damage + 0.5f);
                t->heat_input += sw->target_heat;
            }
            if (t->destroyed) { cw->pulses_due = 0; break; }
        }
    }
    return dealt;
}

void combat_override(combat_unit *u)
{
    if (u->shutdown_pending && !u->shutdown) u->override = 1;
}

int combat_health(const combat_unit *u)
{
    int l;
    float h = 0;
    for (l = 0; l < MEK_LOC_COUNT; l++) h += u->armor[l] + u->rear[l] + u->internal[l];
    return (int)h;
}

int combat_out_of_weapons(const combat_unit *u)
{
    /* 0x10020880: 1 only when the unit HAS weapon slots (+0xa8 != 0) and none is usable (slot +8 != -1 and +0x20 != 0;
     * here a weapon left empty is state -1). An unarmed unit (a vehicle with no weapons, MARO's limousine) is not
     * "out of weapons" - it never takes the forced flee (0x1001ea40) */
    int i;
    if (u->weapon_count <= 0) return 0;
    for (i = 0; i < u->weapon_count; i++) if (u->weapons[i].state != -1) return 0;
    return 1;
}

float combat_max_range(const combat_unit *u)
{
    int i;
    float r = 0;
    for (i = 0; i < u->weapon_count; i++) if (range_cm(u->weapons[i].weapon) > r) r = range_cm(u->weapons[i].weapon);
    return r;
}

void combat_trigger(combat_unit *u, float distance) { combat_trigger_mask(u, distance, 0xFFFFFFFFu); }

void combat_trigger_mask(combat_unit *u, float distance, uint32_t mask)
{
    int i;
    if (u->destroyed || u->shutdown || u->offline) return;
    /* GBL uses one latch for the single weapon and all group triggers. */
    if (u->human) {
        if (u->fire_latch) return;
        mask &= u->fire_held;
    }
    for (i = 0; i < u->weapon_count; i++) {
        combat_weapon *cw = &u->weapons[i];
        if (i < 32 && !(mask & (1u << i))) continue;
        if (!selectable(cw->weapon)) continue;   /* GBL: the AMS fires by itself (msim gbl_ams_step) */
        const sim_weapon *sw = &WT[cw->weapon];
        if (cw->state == CW_READY && cw->ammo != 0 && u->internal[cw->location] > 0 && !u->loc_gone[cw->location] &&
            (u->human || distance <= range_cm(cw->weapon)) &&
            /* AI (0x100232b0): fire a weapon only if heat + its heat stays under 65 */
            !(u->hold_fire_above > 0 && u->heat + sw->heat >= u->hold_fire_above)) {
            if (u->human) arm_volley(u, cw);
            else start_volley(u, cw);
        }
    }
}

/* GBL: a weapon the pilot and the AI can select (flags +0x08 bit 4: 0x53af0 / 0x53bb0 / 0x53c50 / 0x53d00 skip the AMS);
 * every weapon in the base game */
static int selectable(int w) { const sim_weapon_gx *x = sim_wx(w); return !x || (x->flags & 4) != 0; }
int combat_weapon_selectable(int w) { return selectable(w); }

/* 0x10043f80: the selection moves to the next weapon that is still there */
static void ai_next_weapon(combat_unit *u)
{
    int k, n = u->weapon_count, i = u->ai_sel;
    for (k = 1; k <= n; k++) {
        int j = (i + k) % n;
        if (u->weapons[j].state >= 0 && !u->loc_gone[u->weapons[j].location] && u->internal[u->weapons[j].location] > 0 && selectable(u->weapons[j].weapon)) { u->ai_sel = j; break; }
    }
}

/* engine 0x100232b0: the weapon that passes stays selected (+0xac), returned; -1 none */
static int ai_choose(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    int tries, n = u->weapon_count;
    if (u->destroyed || n <= 0) return -1;
    if (u->ai_sel < 0 || u->ai_sel >= n) u->ai_sel = 0;
    for (tries = 0; tries < n; tries++) {
        int i = u->ai_sel;
        combat_weapon *cw = &u->weapons[i];
        const sim_weapon *sw = &WT[cw->weapon];
        int usable = cw->state >= 0 && u->internal[cw->location] > 0 && !u->loc_gone[cw->location] && selectable(cw->weapon);
        /* 0x100151a0: 3 inside the minimum range (+0x3c), 2 inside the range, 1 at it, 0 beyond: fires on 1-2 */
        /* GBL 0x2ec90 with the group-fire flag: the heat of every ready weapon with ammunition summed - the loop reads the
         * CURRENT slot each pass (a slip), so weapon_count x its heat, and its ammunition the same way */
        float hsum = u->group_fire ? sw->heat * (float)n : sw->heat;
        if (usable && distance >= (float)sw->field3c && distance <= range_cm(cw->weapon) &&
            hsum + u->heat < 65.0f && cw->state == CW_READY && cw->ammo != 0 &&
            rng(ctx, (unsigned)(sw->refire / 91 + 1)) == 0)   /* GBL 0x2ec90: refire / 0x5b + 1 */
            return i;
        ai_next_weapon(u);
    }
    return -1;
}

int combat_ai_fire(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    if (u->shutdown || u->offline) return -1;
    int i = ai_choose(u, distance, rng, ctx);
    if (i >= 0) start_volley(u, &u->weapons[i]);
    return i;
}

int combat_ai_select(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    return ai_choose(u, distance, rng, ctx);
}

uint32_t combat_ai_trigger(combat_unit *u)
{
    int n = u->weapon_count;
    uint32_t held = 0, started = 0;
    u->fire_group_held = 0;
    if (u->destroyed || u->shutdown || u->offline || n <= 0) return 0;
    if (u->ai_sel < 0 || u->ai_sel >= n) u->ai_sel = 0;
    if (u->ai_trigger) {
        u->fire_group_held = u->group_fire;
        /* GBL 0x2ec25 posts fire-all for the group-fire profile. 0x54030
         * starts each ready selectable weapon and restores the selection. */
        for (int i = 0; i < n; i++) {
            combat_weapon *cw = &u->weapons[i];
            if ((!u->group_fire && i != u->ai_sel) || cw->state < 0 || !selectable(cw->weapon)) continue;
            held |= 1u << i;
            if (u->ai_latch || cw->state != CW_READY) continue;
            started |= 1u << i;
            arm_volley(u, cw);
        }
        u->ai_latch = 1;
    } else if (u->ai_latch) {
        /* GBL 0x534c3: release advances the selected weapon once. */
        u->ai_latch = 0;
        ai_next_weapon(u);
    }
    u->fire_held = held;
    return started;
}

int combat_next_projectile_ex(combat_unit *u, int *first) { return combat_next_projectile_at(u, first, NULL); }
int combat_next_projectile_at(combat_unit *u, int *first, int *loc) { return combat_next_projectile_h(u, first, loc, NULL, NULL, NULL); }
float combat_last_age;
int combat_next_projectile_h(combat_unit *u, int *first, int *loc, int *homing, unsigned *effects, int *mount)
{
    int i;
    for (i = 0; i < u->weapon_count; i++)
        if (u->weapons[i].pulses_due > 0) {
            combat_weapon *cw = &u->weapons[i];
            combat_last_age = cw->pulse_age[0];   /* first due, first out */
            if (first) *first = !!(cw->pulse_fx[0] & COMBAT_PULSE_FIRST);
            if (effects) *effects = cw->pulse_fx[0];
            cw->pulses_due--;
            memmove(cw->pulse_age, cw->pulse_age + 1, (size_t)cw->pulses_due * sizeof *cw->pulse_age);
            memmove(cw->pulse_fx, cw->pulse_fx + 1, (size_t)cw->pulses_due * sizeof *cw->pulse_fx);
            if (loc) *loc = u->weapons[i].location;
            if (homing) *homing = cw->homing;
            if (mount) *mount = cw->mount_slot;
            return u->weapons[i].weapon;
        }
    return -1;
}

int combat_next_projectile(combat_unit *u) { return combat_next_projectile_ex(u, NULL); }
int combat_weapon_kind(int w) { return (w >= 0 && w < WN) ? WT[w].type : -1; }
int combat_weapon_has_object(int w) { return w >= 0 && w < WN && !(WT[w].type == 7 && WT[w].visual < 0); }   /* +0x14: 0 only for the flamer (3D edition table) */
float combat_weapon_damage(int w) { return (w >= 0 && w < WN) ? WT[w].damage : 0; }
int combat_weapon_sound(int w) { return (w >= 0 && w < WN) ? WT[w].sound : 0; }
int combat_weapon_visual(int w) { return (w >= 0 && w < WN) ? WT[w].visual : -1; }

void combat_damage_at(combat_unit *t, float dmg, int loc, unsigned *rng)
{
    const char *was = combat_damage_src;
    combat_damage_src = "area";
    apply_damage_at(t, dmg, 0, loc, rng);
    combat_damage_src = was;
}

int combat_hit(combat_unit *t, int w, int loc, float rel_angle, unsigned *rng)
{
    int rear;
    if (w < 0 || w >= WN) return 0;
    while (rel_angle > 180.0f) rel_angle -= 360.0f;
    while (rel_angle < -180.0f) rel_angle += 360.0f;
    rear = rel_angle > -90.0f && rel_angle < 90.0f;
    apply_damage_at(t, WT[w].damage, rear, loc, rng);
    t->heat_input += WT[w].target_heat;
    return (int)(WT[w].damage + 0.5f);
}

int combat_crit_ammo(combat_unit *u)
{
    int l, k, b;
    if (u->destroyed) return 0;
    for (b = 0; b < u->bin_count; b++) {
        if (u->bins[b].id / 100 <= 100 || u->bins[b].rounds < 1) continue;   /* LRM 20 ammunition never explodes (0x1001680a) */
        for (l = 0; l < 8; l++) {
            if (u->loc_gone[l]) continue;
            for (k = 0; k < u->slot_count[l]; k++)
                if (u->slots[l][k] == u->bins[b].id) { crit_item(u, l + 1, k, 0); return 1; }
        }
    }
    return 0;
}

int combat_jettison(combat_unit *u, int wi)
{
    combat_weapon *cw;
    if (!u || wi < 0 || wi >= u->weapon_count) return 0;
    cw = &u->weapons[wi];
    if (WT[cw->weapon].per_volley <= 0 || cw->ammo <= 0) return 0;   /* an energy weapon (-1) or empty */
    /* engine 0x10044220: the count goes to 0 and the weapon is spent (state -1); its bins are left as they are,
     * which is harmless - a bin feeding a weapon with no rounds neither explodes nor cooks off (0x100167b0, 0x10015e10) */
    cw->ammo = 0;
    cw->state = -1; cw->shots = 0;
    return 1;
}

int combat_has_masc(const combat_unit *u)
{
    int l, k;
    for (l = 0; l < 8; l++) for (k = 0; k < MEK_SLOTS; k++) if (u->slots[l][k] >= 5000 && u->slots[l][k] < 5050) return 1;
    return 0;
}

float combat_weapon_range(int w) { return (w >= 0 && w < WN) ? range_cm(w) : 0; }
float combat_weapon_speed(int w) { return (w >= 0 && w < WN) ? (float)WT[w].speed : 0; }
int   combat_weapon_life(int w) { return (w >= 0 && w < WN) ? WT[w].life : 0; }
int   combat_weapon_drop(int w) { return (w >= 0 && w < WN) ? WT[w].drop : 0; }

void combat_jets_forward(combat_unit *u, int on, float dt, float *hvel)
{
    u->jet_forward = on;
    if (on && u->jets > 0 && u->jet_fuel > 0 && !u->no_jump && !u->shutdown) *hvel += u->jet_ddy * dt * COMBAT_TICKS_PER_S;
}

int32_t combat_gravity_fixed(float gravity_g)
{
    /* GBL PLNT loader 0x4f59f, 16.16 cm/tick squared. */
    const int64_t g = (int64_t)lrintf(gravity_g * 65536.0f);
    return (int32_t)((g * 0x794 + 32768) >> 16);
}

/* GBL 0x2731a: add the signed acceleration to velocity, and move by the
 * whole centimetres of the average 16.16 velocity over the frame. */
static int32_t vertical_distance(int32_t velocity, int32_t acceleration, int32_t ticks, int32_t *end_velocity)
{
    const int64_t change = (int64_t)acceleration * ticks;
    *end_velocity = (int32_t)(velocity + change);
    return (int32_t)(((velocity + (change >> 1)) * ticks) >> 16);
}

/* GBL 0x270a6 applies damping only while rising. Turning or using
 * directional jets cancels lift and leaves gravity while rising. */
static int32_t jet_acceleration(int32_t velocity, int32_t gravity, int32_t thrust, int32_t damping, int directional)
{
    if (directional) return velocity > 0 ? -gravity : 0;
    const int32_t lift = thrust - gravity;
    if (velocity <= 0 || damping <= 0) return lift;
    const int64_t drag = (-(int64_t)lift * 3640 * velocity + 32768) >> 16;
    return lift + (int32_t)(drag / damping);
}

static float vertical_move(const combat_unit *u, int jet, float ticks, int frame_ticks, float *end_velocity)
{
    const int32_t gravity = combat_gravity_fixed(g_planet.gravity_g);
    if (frame_ticks >= 0) {
        const int32_t current = (int32_t)lrintf(u->vy * 65536.0f);
        const int32_t acceleration = jet ? jet_acceleration(current, gravity, (int32_t)lrintf(u->jet_ddy * 65536.0f),
                                                            (int32_t)g_planet.jet_damping, u->jet_forward) : -gravity;
        int32_t velocity;
        const float distance = (float)vertical_distance(current, acceleration, frame_ticks, &velocity);
        if (end_velocity) *end_velocity = (float)velocity / 65536.0f;
        return distance;
    }
    const float g = (float)gravity / 65536.0f;
    float a = -g;
    if (jet) a = u->jet_ddy - g + (u->vy > 1e-7f ? (g - u->jet_ddy) / g_planet.jet_damping * u->vy * 3640.0f : 0);
    if (jet && u->jet_forward) a = u->vy > 1e-7f ? -g : 0;
    if (end_velocity) *end_velocity = u->vy + a * ticks;
    return (0.5f * a * ticks + u->vy) * ticks;
}

static int jets_held(const combat_unit *u, int jetting)
{
    return jetting && u->jets > 0 && !u->no_jump && !u->shutdown && !u->destroyed && u->jet_fuel >= 0;
}

static float jet_fuel_after_burn(const combat_unit *u, float ticks)
{
    return u->inf_jets ? u->jet_fuel : fmaxf(0.0f, u->jet_fuel - ticks);
}

int combat_jets(combat_unit *u, int jetting, float dt, int frame_ticks, unsigned *rng)
{
    const float ticks = frame_ticks >= 0 ? (float)frame_ticks : dt * COMBAT_TICKS_PER_S;
    /* engine 0x1001a58a: with the input held (and the mech up) the tank only drains - to 0, never refilling while
     * held; it refills a quarter tick per tick only with the input released; thrust (and jet heat) only while the
     * tank holds fuel after this frame's burn. A tank at -2 (no jets: gyro / last jet lost) does neither */
    const int held = jets_held(u, jetting);
    int jet;
    u->landed_vy = 0;
    if (u->jets > 0 && u->jet_fuel >= 0) {
        if (held) {
            u->jet_fuel = jet_fuel_after_burn(u, ticks);
            u->jet_refill_acc = 0;
        } else if (u->jet_fuel >= COMBAT_JET_FUEL_MAX) {
            u->jet_fuel = COMBAT_JET_FUEL_MAX;
            u->jet_refill_acc = 0;
        } else if (frame_ticks >= 4) {
            /* GBL 0x27fd7 adds a quarter of the frame's whole ticks. */
            u->jet_fuel += (float)(frame_ticks / 4);
            u->jet_refill_acc = 0;
        } else {
            /* At native refresh rates above the original's usable range,
             * carry short frames into a 30 Hz refill step. */
            u->jet_refill_acc += dt * 30.0f;
            const int refill = (int)u->jet_refill_acc;
            u->jet_refill_acc -= (float)refill;
            u->jet_fuel = fminf(COMBAT_JET_FUEL_MAX, u->jet_fuel + (float)refill);
        }
    }
    jet = held && u->jet_fuel > 0;
    u->jet_on = jet;   /* 0x1001a180 (0x1001a679 / 0x1001a688): firing with fuel left clears object +0x80 bits 2 / 0 - the walk keys hold */
    if (jet) {
        u->heat_input += ticks * (float)u->jets * 0.005859375f;     /* 3/512 per jet per tick */
    }
    /* standing / walking (engine 0x10019310 -> 0x10019e28): the unit stands only with its feet at or under the ground
     * (asked at its centre height, 0x10010080: the highest surface within 10 m of the centre, else the highest below) -
     * walked up a slope it is set on it; off anything lower, a downhill step too, it is airborne (+0x78 clear, 0x10019dde)
     * and falls at the planet's gravity until its feet reach the ground: no snap-down */
    if (!jet && fabsf(u->vy) < 1e-7f && u->y <= u->ground) { u->y = u->ground; u->vy = 0; return 0; }
    float end_velocity;
    u->y += vertical_move(u, jet, ticks, frame_ticks, &end_velocity);
    u->vy = end_velocity;
    if (u->y < u->ground) {
        combat_land(u, u->vy, rng);
        return 0;
    }
    /* GBL 0x27745 keeps the vertical velocity when the step ends on the surface. */
    return u->y > u->ground;
}

/* GBL 0x26e17 starts with the old ground contact. A step off a ledge
 * finishes at its previous height, and the new surface can still lift it. */
void combat_jets_after_move(combat_unit *u, int jetting, float dt, int frame_ticks,
                             float prior_ground, int was_standing, unsigned *rng)
{
    const float current_ground = u->ground;
    if (was_standing && !combat_jets_firing(u, jetting, dt, frame_ticks))
        u->ground = fmaxf(prior_ground, current_ground);
    combat_jets(u, jetting, dt, frame_ticks, rng);
    u->ground = current_ground;
}

/* GBL 0x2777b divides the excess landing speed before multiplying by 50. */
static int32_t landing_impact_damage(int32_t velocity)
{
    if (velocity >= -0x102762) return 0;
    return (int32_t)((int64_t)(velocity + 0x102762) * 65536 / -0x204ec4 * 50);
}

void combat_land(combat_unit *u, float vy, unsigned *rng)
{
    const int32_t damage = landing_impact_damage((int32_t)lrintf(vy * 65536.0f));
    if (damage > 0 && !u->no_collision_damage && !u->destroyed) {
        const float dmg = (float)damage / 65536.0f;
        combat_damage_src = "fall";
        apply_damage_at(u, dmg, 0, 8, rng);
        apply_damage_at(u, dmg, 0, 7, rng);
        combat_damage_src = "weapon";
    }
    u->landed_vy = vy;
    u->y = u->ground;
    u->vy = 0;
}

int combat_jets_firing(const combat_unit *u, int jetting, float dt, int frame_ticks)
{
    const float ticks = frame_ticks >= 0 ? (float)frame_ticks : dt * COMBAT_TICKS_PER_S;
    return jets_held(u, jetting) && jet_fuel_after_burn(u, ticks) > 0.0f;
}

float combat_jets_dy(const combat_unit *u, int jetting, float dt, int frame_ticks, float *end_velocity)
{
    /* combat_jets' vertical move for this frame without making it (engine 0x10019310: the move 0x1000b5e0 gets
     * (v + a ticks / 2) ticks in y with the x / z parts) - the same fuel, thrust and standing rules */
    const float ticks = dt * COMBAT_TICKS_PER_S;
    const int jet = combat_jets_firing(u, jetting, dt, frame_ticks);
    if (end_velocity) *end_velocity = u->vy;
    if (!jet && fabsf(u->vy) < 1e-7f && u->y <= u->ground) return 0.0f;
    return vertical_move(u, jet, ticks, frame_ticks, end_velocity);
}

/* engine 0x1000c1f0: where a collision lands, by the contact normal (pointing from what was struck toward the unit, y up):
 * normal y below -0.866 (struck from above: the unit ran up into it) - the head, the damage x max(1, 2 x the other's
 * tonnage / its own) when the other is a unit; normal y above 0.7071 (ground-like, or on top of a unit) - half to each
 * leg; else by the bearing of the struck surface from the torso's facing: 45-135 degrees to a side that arm, else that
 * side's torso */
static void collide(combat_unit *u, float speed, const float normal[3], double facing, int other_tons, int latch, unsigned *rng)
{
    /* GBL 0x20ca0 / 0x20ae0: S over 200000 (16.16 cm/tick; S = the DOS length (4 max + mid + min) / 4 of the velocity, or of
     * the difference of the two units' velocities): ((S - 200000) << 16) / 1300000 x 3 (the 3Dfx DLL 3.069 / 0.0501 x 3) */
    const int32_t impact = (int32_t)lrintf(speed * 65536.0f);
    if (latch) u->blocked = 1;   /* terrain (0x10019d84 -> 0x1000c3c0) and a unit (0x10019d77 -> 0x1000c160) alike: every contact
                                  * frame - the impact cuts the velocity to a quarter (msim_world_impact), so pressing on stays
                                  * under the threshold; blocked = the contact (the player's impact-sound latch 0x1007c338) */
    if (impact <= 200000 || u->destroyed || u->invulnerable || u->no_collision_damage || mw2_development_env("MW2_NO_COLLISION_DAMAGE")) return;   /* Combat Variables */
    int64_t damage = (int64_t)(impact - 200000) * 65536 / 1300000 * 3;
    const int32_t normal_y = (int32_t)lrintf(normal[1] * 65536.0f);
    if (normal_y < -0xddb4) {                    /* from above: the head (GBL 0x20b80) */
        if (other_tons > 0) {   /* a unit: x 4 x its tonnage / the unit's own, at least x 1 (GBL 0x20b9a; the 3Dfx DLL x 2) */
            const int64_t head_damage = damage * 4 * other_tons / (u->tons > 0 ? u->tons : 1);
            if (head_damage > damage) damage = head_damage;
        }
        apply_damage_at(u, (float)damage / 65536.0f, 0, 1, rng);
        return;
    }
    if (normal_y > 0xb505) {                     /* ground-like: half to each leg */
        const float legs = (float)(damage >> 1) / 65536.0f;
        apply_damage_at(u, legs, 0, 7, rng);
        apply_damage_at(u, legs, 0, 8, rng);
        return;
    }
    const float dmg = (float)damage / 65536.0f;
    const int32_t nx = (int32_t)lrintf(-normal[0] * 65536.0f);
    const int32_t nz = (int32_t)lrintf(-normal[2] * 65536.0f);
    int32_t relative = dos_atan2(nx, nz) - (int32_t)lrint(facing * 65536.0);
    while (relative > 180 * 65536) relative -= 360 * 65536;
    while (relative < -180 * 65536) relative += 360 * 65536;
    /* GBL 0x20b80: the bearing of the struck surface off the heading + twist; (0, 180]: 45-135 the right arm (5), else the
     * right torso (2); else -135..-45 the left arm (6), else the left torso (4) - the band edges included */
    if (relative > 0) apply_damage_at(u, dmg, 0, (relative >= 45 * 65536 && relative <= 135 * 65536) ? 5 : 2, rng);
    else apply_damage_at(u, dmg, 0, (relative >= -135 * 65536 && relative <= -45 * 65536) ? 6 : 4, rng);
}

void combat_collision(combat_unit *u, float speed, const float normal[3], double facing, unsigned *rng)
{
    combat_damage_src = "terrain";
    collide(u, speed, normal, facing, 0, 1, rng);
    combat_damage_src = "weapon";
}

void combat_collision_unit(combat_unit *u, float dv, const float normal[3], double facing, int other_tons, unsigned *rng)
{
    combat_damage_src = "unit";
    collide(u, dv, normal, facing, other_tons, 0, rng);
    combat_damage_src = "weapon";
}

float combat_armor_mult(int player, int alliance, int difficulty)
{
    /* engine 0x10041410 (0x1004144a..: DAT_1024bfc4 the player's, DAT_1024bfc0 another alliance's, local the player's
     * side's; applied at 0x100419b8..), DOS 0x4c760 (DAT_000961d8 / DAT_000961d4 / local): by Combat Variables
     * difficulty (DAT_1024ac6c + 5) 0 / 1 / 2. Another value leaves the statics as they were (4 / 4 as loaded): taken as 2 */
    static const float SIDE[3] = {3.0f, 3.0f, 4.0f}, OTHER[3] = {1.0f, 3.0f, 4.0f};
    if (difficulty < 0 || difficulty > 2) difficulty = 2;
    if (player) return 4.0f;
    return alliance == 0 ? SIDE[difficulty] : OTHER[difficulty];   /* 0x10019040: the unit's star's alliance */
}

void combat_set_armor_mult(combat_unit *u, float mult)
{
    /* engine 0x10041410 / DOS 0x4c760: after the MEK copy, armour and rear armour x the factor (16.16 in DOS);
     * the structure is not scaled. The damage display level is a ratio to the starting value (armor_max) */
    int l;
    for (l = 0; l < MEK_LOC_COUNT; l++) {
        u->armor[l] *= mult;
        u->rear[l] *= mult;
        u->armor_max[l] = (int)((float)u->armor_max[l] * mult);
        u->rear_max[l] = (int)((float)u->rear_max[l] * mult);
    }
    u->armor_mult *= mult;
}

/* GBL MW2.EXE 0x4dc98..0x4dd7b (in the loader 0x4d670): the dissipation per tick per heat sinking point (16.16), by the
 * temperature as the loader finds it when the unit is built (DAT_000a5bf8: 25 until the PLNT chunk is read - most
 * missions build every unit first, so their units sink at the temperate rate on any planet; combat_set_load_temperature) - an AI unit, and the player at difficulty 1 (MW2DIF +5): 250 at -100 or
 * colder, 100 below -30, 45 above 50, else 50; the player at difficulty 0: 350 / 140 / 70 (no hot tier); difficulty 2:
 * 225 / 67 / 36 / 45; another difficulty value 50 whatever the temperature. The port had the 3Dfx DLL's tiers (no -100
 * tier: BRAN, CLAI, PETE, ZACK sank 2.5x slower than GBL; difficulty 2 cold 67.5) */
int combat_sink_rate(int player, int difficulty, int temperature)
{
    int cold2 = temperature <= -100, cold = temperature < -30, hot = temperature > 50;
    if (!player || difficulty == 1) return cold2 ? 250 : cold ? 100 : hot ? 45 : 50;
    if (difficulty == 0) return cold2 ? 350 : cold ? 140 : 70;
    if (difficulty == 2) return cold2 ? 225 : cold ? 67 : hot ? 36 : 45;
    return 50;
}

void combat_set_player_difficulty(combat_unit *u, int difficulty)
{
    /* the unit was set up at the AI / difficulty 1 rate (combat_init) */
    float r1 = (float)combat_sink_rate(0, 1, u->sink_temp), rp = (float)combat_sink_rate(1, difficulty, u->sink_temp);
    u->sink_per_tick = u->sink_per_tick / r1 * rp;
}
