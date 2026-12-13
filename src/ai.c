/* ai.c - see ai.h. */
#include "ai.h"
#include "mek.h"

#include <math.h>
#include "simmath.h"   /* (atan2f the same on every build) */
#include <stdio.h>
#include <string.h>

static const char *NAMES[9] = {"DEFLT", "FDEFEND", "FDESTROY", "FLEAVE", "FRECON", "LDEFEND", "LDESTROY", "LLEAVE", "LRECON"};

const char *ai_state_name(int s)
{
    static const char *n[13] = {"idle", "avoid", "target", "attack", "flee", "follow", "recon", "patrol", "godirect", "?", "rest", "shutdown", "dead"};
    return (s >= 0 && s < 13) ? n[s] : "?";
}

int ai_load(ai_library *lib, prj_archive *a)
{
    int p, i, r;
    memset(lib, 0, sizeof *lib);
    for (p = 0; p < 9; p++) {
        prj_record rec;
        ai_program *g = &lib->progs[p];
        size_t o;
        snprintf(g->name, sizeof g->name, "%s", NAMES[p]);
        if (prj_read_named(a, "AIT", NAMES[p], &rec) != PRJ_OK) continue;
        if (rec.size >= 2) {
            const uint8_t *d = rec.data;
            int n = d[0] | (d[1] << 8), first = 0;
            if (n > 16) n = 16;
            g->state_count = n;
            for (i = 0; i < n && 2 + (size_t)i * 4 + 4 <= rec.size; i++) {
                g->states[i] = (int16_t)(d[2 + i * 4] | (d[3 + i * 4] << 8));
                g->rule_count[i] = (int16_t)(d[4 + i * 4] | (d[5 + i * 4] << 8));
                g->first_rule[i] = (int16_t)first;
                first += g->rule_count[i] > 0 ? g->rule_count[i] : 0;
            }
            o = 2 + (size_t)n * 4;
            for (r = 0; r < first && r < 48 && o + 12 <= rec.size; r++, o += 12) {
                ai_rule *u = &g->rules[r];
                u->cond = (uint16_t)(d[o] | (d[o + 1] << 8));
                u->cond_ref = (uint16_t)(d[o + 2] | (d[o + 3] << 8));
                u->range = (int16_t)(d[o + 4] | (d[o + 5] << 8));
                u->action = d[o + 6];
                u->next_state = d[o + 7];
                u->b8 = d[o + 8];
                u->ref = (uint16_t)(d[o + 9] | (d[o + 10] << 8));
            }
            g->total_rules = r;
        }
        prj_record_free(&rec);
        lib->count++;
    }
    return lib->count == 9 ? 0 : -1;
}

static unsigned ai_rand(ai_mind *m, unsigned n)
{
    if (m->roll) return m->roll(m->roll_context, n);
    m->rng = m->rng * 1103515245u + 12345u;
    return n ? ((m->rng >> 16) & 0x7FFF) % n : 0;
}

void ai_post(ai_mind *m, int cond) { if (m->event_cond == 0) m->event_cond = cond; }

void ai_init(ai_mind *m, int order_prog)
{
    memset(m, 0, sizeof *m);
    m->rng = 0x1234567u ^ (unsigned)order_prog;
    m->weave = 1;
    m->state = AI_IDLE;
    m->progs[0] = AIP_DEFLT;
    m->progs[1] = order_prog;
    m->progs[2] = -1;
    m->sweep_dir = 1;
    m->man = m->prev_man = m->forced_man = -1;
    m->flank_slot = -1;
    m->mech_rules = 1;   /* a mech until ai_set_class says otherwise */
    m->tgt = m->event_who = m->post_who = -2;
}

/* The nav steering, GBL MW2.EXE 0x22ce0 (base DOS 0x229e0, the same code): on the 16.16 error in WHOLE degrees,
 * d = (err >> 16) % 360 (sar: floored); > 45 / < -45 -> +-0x3333333 (819.2 of 1024), else ((d << 16) / 45) x 0x3333333
 * >> 16 rounded (shrd + adc) - an error in [0, 1) degree steers nothing and one in [-1, 0) a full degree's worth, so the
 * autopilot settles 0-1 degree right of the nav's bearing (base DOSBox TNJ4 Alpha -> Beta: ~7 m west of the straight
 * line from 470 m in). The 3Dfx DLL's float form (0x10013600, err x 18.2044) is not GBL's */
int32_t ai_nav_turn(int32_t error)
{
    const int32_t degrees = error >> 16;
    if (degrees > 45) return 0x3333333;
    if (degrees < -45) return -0x3333333;
    const int32_t fraction = degrees * 65536 / 45;
    const int64_t product = (int64_t)fraction * 0x3333333;
    return (int32_t)((product + 32768) >> 16);
}

static float wrap180(float a)
{
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}

/* ---- the unit's own nav points (GBL 0x2a010: flag 1, owner the unit, 30 m radius; ai_mind.guard, in table order) as
 * patrol (state 7, msim.c) and the attack manoeuvres 1, 7 and 12 make them. GBL 0x236d0 deletes them walking the table by
 * index while each deletion (0x2a090) shifts the rest down: every other one goes (the port keeps a unit's points apart
 * from the other units' - ASSUMED none in between, as msim.c's guard). 0x2a090 also pulls a goal index +0x148 behind a
 * deleted point down by one */
void ai_guard_drop(ai_mind *m)
{
    int r, w = 0;
    for (r = 1; r < m->guard_n; r += 2, w++) { m->guard[w][0] = m->guard[r][0]; m->guard[w][1] = m->guard[r][1]; }
    m->guard_n = w;
    m->goal_pt /= 2;
}
static void own_add(ai_mind *m, float x, float z)   /* 0x2a010 (refused past 0x80 points in the table) */
{
    if (m->guard_n >= 16) return;
    m->guard[m->guard_n][0] = x; m->guard[m->guard_n][1] = z;
    m->guard_n++;
}
/* the goal +0x148 = the next own point after index i (0x238b0 -> 0x2af90 -> 0x2a210 with 0x2a420's own-point filter, the
 * search running on through the unit and thing groups and round to the table's start): i = -1 the first own point
 * (0x238b0(0x100) searches from index 1 - the mission's nav points come first); the steering point follows it */
static void own_goal(ai_mind *m, int i)
{
    if (m->guard_n <= 0) return;   /* none: 0x2a210 marks +0xdc 0x1000 and the goal stays */
    m->goal_pt = (i + 1) % m->guard_n;
    if (m->goal_pt < 0) m->goal_pt = 0;
    m->flank_x = m->guard[m->goal_pt][0];
    m->flank_z = m->guard[m->goal_pt][1];
}
/* GBL 0x2d350: the point d cm out in slot k (16-way) of a unit: (d / 0xa6804[k], d / 0xa6808[k]) (0 for a 0 divisor) in
 * its frame (0x1e790 / 0x3b98c, the object's matrix: heading h; the rotation manoeuvre 1 uses) - on a square, not a circle */
static void slot_point(float cx, float cz, float h, int k, float d, float *x, float *z)
{
    static const int DX[16] = {0, 2, 1, 1, 1, 1, 1, 2, 0, -2, -1, -1, -1, -1, -1, -2};
    static const int DZ[16] = {1, 1, 1, 2, 0, -2, -1, -1, -1, -1, -1, -2, 0, 2, 1, 1};
    float a = h * 3.14159265f / 180.0f, lx, lz;
    int di = (int)d;
    lx = DX[k & 15] ? (float)(di / DX[k & 15]) : 0.0f;
    lz = DZ[k & 15] ? (float)(di / DZ[k & 15]) : 0.0f;
    *x = cx + cosf(a) * lx + sinf(a) * lz;
    *z = cz - sinf(a) * lx + cosf(a) * lz;
}
/* GBL 0x23740 (manoeuvre 12; patrol entry 7): four own points round the target at x - r, z - r, x + r, z + r (r 0x22b80:
 * a unit 100 m - an attack target is always a unit, 0x2cb80), the goal the first own point */
static void own_square(ai_mind *m, const ai_view *v)
{
    own_add(m, v->enemy_x - 10000.0f, v->enemy_z);
    own_add(m, v->enemy_x, v->enemy_z - 10000.0f);
    own_add(m, v->enemy_x + 10000.0f, v->enemy_z);
    own_add(m, v->enemy_x, v->enemy_z + 10000.0f);
    own_goal(m, -1);
}

/* the rule's reference (engine 0x10011d20 resolves cond_ref with 0x10013400; the condition iterates it with
 * 0x10013a50): 0x40 the current target (+0x14e), 0x2a the assigned goal (+0x14c), 0x2101 the assigned nav (+0x16a),
 * 0x2201 my leader, 0x4201 the enemies. Gives the distance and the reference's radius (0x10013450: a nav point's
 * radius, objects 100 m). Returns 0 when the reference is none / excluded (0x10013c40). */
static int ref_get(const ai_mind *m, const ai_view *v, int ref, float *d, float *radius, int *is_enemy)
{
    *radius = 10000.0f;
    *is_enemy = 0;
    switch (ref) {
    case 0x2a:
        if (!v->has_goal) return 0;
        *d = v->goal_dist; *radius = v->goal_radius >= 100.0f ? v->goal_radius : 10000.0f;
        return 1;
    case 0x2101:
        if (!v->navref_ok) return 0;
        *d = v->navref_dist; *radius = v->navref_radius >= 100.0f ? v->navref_radius : 10000.0f;
        return 1;
    case 0x2201:
        if (!v->leader_ok) return 0;
        *d = v->leader_dist;
        return 1;
    case 0x40:
        if (m->to_navref) return ref_get(m, v, 0x2101, d, radius, is_enemy);
        if (!m->target && (m->state == AI_GODIRECT || m->state == AI_RECON))
            return ref_get(m, v, 0x2a, d, radius, is_enemy);   /* the order's nav is the "target" there */
        if (!v->has_enemy) return 0;                            /* else the enemy engaged */
        *d = v->enemy_dist; *is_enemy = 1;
        return 1;
    default:
        if (!v->has_enemy) return 0;
        *d = v->enemy_dist; *is_enemy = 1;
        return 1;
    }
}

/* conditions (engine table 0x1024bc70): non-zero = true / a target. Ranges (GPS ranges at +0x15e/+0x162/+0x166,
 * x 100 at load, 250 m when 0): */
static int condition(const ai_mind *m, const ai_rule *r, const ai_view *v)
{
    float d = 0, rad = 10000.0f, R;
    int en = 0, ok = 1;
    if (r->cond >= 1 && r->cond <= 3) ok = ref_get(m, v, r->cond_ref, &d, &rad, &en);
    switch (r->cond) {
    case 1:   /* nearest within R (0x10012b40): -3 unlimited, else metres (a negative code never passes) */
        R = r->range == -3 ? 1e12f : (float)r->range * 100.0f;
        return ok && ((en && v->provoked) || d < R);
    case 2:   /* farthest beyond R (0x10012bf0): -4 / -2 stored ranges, 0 the reference's radius, -3 = 0 */
        R = r->range == -4 ? v->range_c : r->range == -2 ? v->range_b : r->range == 0 ? rad : r->range == -3 ? 0.0f : (float)r->range * 100.0f;
        return ok && d > R;
    case 3:   /* within (0x10012a80): range 0 = the reference's radius, else as condition 1 */
        R = r->range == 0 ? rad : r->range == -3 ? 1e12f : (float)r->range * 100.0f;
        return ok && ((en && v->provoked) || d < R);
    case 4: return m->target;                                                              /* keep current target */
    case 5: return 0;                                                                      /* event only */
    case 6: return m->target && !v->has_enemy;                                             /* target destroyed (flag 4, 0x10013c40) */
    case 7:   /* 0x10012fd0: none while commanded (+0x152 & 3); -2 / -1 stored ranges, 0 the radius; the pick
               * (0x10012de0, msim.c) counts only if the nearest enemy is in range (0x10012b40) */
        if (v->commanded || m->fled) return 0;
        R = r->range == -2 ? v->range_b : r->range == -1 ? v->range_a : r->range == 0 ? 10000.0f : r->range == -3 ? 1e12f : (float)r->range * 100.0f;
        return v->c7_ok && (v->provoked || v->c7_nearest < R);
    default: return 0;
    }
}

/* GBL 0x229e0 and 0x2360a save a state and its target in one slot. */
void ai_save_assignment(ai_mind *m)
{
    m->prev_state = m->state;
    m->saved_tgt = m->tgt;
    m->saved_node_tgt = m->node_tgt;
    m->saved_target = m->target;
    m->saved_to_navref = m->to_navref;
    m->counter = 1;
}

static void ai_restore_assignment(ai_mind *m)
{
    m->counter = 0;
    m->entered = 1;
    m->entered_from = m->state;
    m->state = m->prev_state;
    m->tgt = m->saved_tgt;
    m->node_tgt = m->saved_node_tgt;
    m->target = m->saved_target;
    m->to_navref = m->saved_to_navref;
}

/* actions (engine table 0x1024bc90): non-zero = commit */
static int action(ai_mind *m, const ai_rule *r)
{
    switch (r->action) {
    case 0: return 1;
    case 1: m->counter = 0; return 1;
    case 2: ai_save_assignment(m); return 1;
    case 3:   /* 0x10013320: pop - with nothing pushed the rule commits; else back to the pushed state, no commit */
        if (m->counter == 0) return 1;
        ai_restore_assignment(m);
        m->rule_fired = 1;
        return 0;
    case 4: m->post_cond = r->cond; return 0;   /* 0x100141e0: post (cond, +0xdc) to the leader - itself if it leads; no state change */
    default: return 0;
    }
}

/* engine table 0x1024cdf0 (mechs): rows (manoeuvre, n, next options) */
static const short MAN_TABLE[12][9] = {
    {0, 6, 0, 1, 2, 3, 4, 4, 0}, {1, 5, 0, 1, 2, 3, 4, 0, 0}, {2, 3, 7, 8, 4, 0, 0, 0, 0}, {3, 2, 7, 8, 0, 0, 0, 0, 0},
    {4, 3, 5, 5, 8, 0, 0, 0, 0}, {5, 2, 7, 8, 0, 0, 0, 0, 0}, {6, 1, 6, 0, 0, 0, 0, 0, 0}, {7, 3, 0, 1, 8, 0, 0, 0, 0},
    {8, 5, 0, 1, 2, 3, 4, 0, 0}, {9, 3, 0, 8, 7, 0, 0, 0, 0}, {10, 3, 7, 7, 4, 0, 0, 0, 0}, {11, 2, 3, 1, 0, 0, 0, 0, 0}};

/* GBL MW2.EXE (0xa6e80 .. 0xa6e98 -> 0xa6a8e / 0xa6b78 / 0xa6c62 / 0xa6d4c): the four boss profiles' manoeuvre records,
 * {13 rows, first pick 7, rows}: the first pick is rand(rows - 7) = rand(6), rows 0-5, as the mech table (0x2cb80); the
 * 13th row is the zero terminator. Profile 100 (summoner) = the jumper table 0xa69a4; 102 (executnr) = the mech table with
 * rows 2 {7, 4}, 3 {7}, 7 {0, 1} */
static const short GBL_MAN[4][13][9] = {
    {   /* 100 */
        {0, 7, 0, 1, 2, 3, 4, 4, 4}, {1, 6, 0, 1, 2, 3, 4, 4, 0}, {2, 4, 7, 8, 4, 4, 0, 0, 0}, {3, 4, 7, 8, 4, 4, 0, 0, 0},
        {4, 3, 5, 5, 8, 0, 0, 0, 0}, {5, 2, 7, 8, 0, 0, 0, 0, 0}, {6, 1, 6, 0, 0, 0, 0, 0, 0}, {7, 5, 0, 1, 2, 8, 4, 0, 0},
        {8, 6, 0, 1, 2, 3, 4, 4, 0}, {9, 3, 0, 8, 7, 0, 0, 0, 0}, {10, 4, 7, 7, 4, 4, 0, 0, 0}, {11, 1, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {   /* 101 */
        {0, 7, 0, 0, 0, 0, 0, 8, 8}, {1, 6, 0, 0, 0, 0, 0, 1, 0}, {2, 7, 0, 0, 0, 0, 0, 7, 1}, {3, 1, 0, 0, 0, 0, 0, 0, 0},
        {4, 4, 0, 0, 8, 5, 0, 0, 0}, {5, 4, 0, 0, 7, 8, 0, 0, 0}, {6, 1, 6, 0, 0, 0, 0, 0, 0}, {7, 3, 0, 0, 8, 0, 0, 0, 0},
        {8, 5, 0, 0, 0, 8, 0, 0, 0}, {9, 4, 0, 0, 8, 7, 0, 0, 0}, {10, 3, 0, 0, 7, 0, 0, 0, 0}, {11, 1, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {   /* 102 */
        {0, 6, 0, 1, 2, 3, 4, 4, 0}, {1, 5, 0, 1, 2, 3, 4, 0, 0}, {2, 2, 7, 4, 0, 0, 0, 0, 0}, {3, 1, 7, 0, 0, 0, 0, 0, 0},
        {4, 3, 5, 5, 8, 0, 0, 0, 0}, {5, 2, 7, 8, 0, 0, 0, 0, 0}, {6, 1, 6, 0, 0, 0, 0, 0, 0}, {7, 2, 0, 1, 0, 0, 0, 0, 0},
        {8, 5, 0, 1, 2, 3, 4, 0, 0}, {9, 3, 0, 8, 7, 0, 0, 0, 0}, {10, 3, 7, 7, 4, 0, 0, 0, 0}, {11, 2, 3, 1, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {   /* 103 */
        {0, 7, 0, 0, 0, 0, 0, 2, 8}, {1, 6, 0, 0, 0, 0, 0, 1, 0}, {2, 7, 0, 0, 0, 0, 0, 7, 1}, {3, 1, 0, 0, 0, 0, 0, 0, 0},
        {4, 4, 0, 0, 8, 5, 0, 0, 0}, {5, 4, 0, 0, 7, 8, 0, 0, 0}, {6, 1, 6, 0, 0, 0, 0, 0, 0}, {7, 3, 0, 0, 8, 0, 0, 0, 0},
        {8, 5, 0, 0, 0, 8, 0, 0, 0}, {9, 4, 0, 0, 8, 7, 0, 0, 0}, {10, 3, 0, 0, 7, 0, 0, 0, 0}, {11, 1, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0}},
};
/* GBL 0xa62dc (count 4 at 0xa633c), 0x18 bytes: {+0 record, +4 skill, +8 pilot level, +0xc engage range cm, +0x10 -1,
 * +0x14 group fire} */
static const int GBL_PROF[4][4] = { {1, 1, 0, 0}, {1, 1, 25000, 0}, {1, 1, 5000, 1}, {1, 1, 20000, 0} };
int ai_gbl_profile(ai_mind *m, int gps_skill, int *skill, int *level, int *group_fire)
{
    /* 0x217b0: skill above 6 -> profile (skill / 100 - 1, skill % 100) - only the first group (100-103) exists; a skill
     * 7..99 would read through a NULL entry (no data does it) */
    int k = gps_skill - 100;
    if (k < 0 || k > 3) return 0;
    m->man_table = GBL_MAN[k];
    m->man_rows = 13;
    m->man_first = 7;
    m->engage_range = GBL_PROF[k][2] ? (float)GBL_PROF[k][2] : 15000.0f;   /* 0x2c970: 0 -> 15000 */
    if (skill) *skill = GBL_PROF[k][0];
    if (level) *level = GBL_PROF[k][1];
    if (group_fire) *group_fire = GBL_PROF[k][3];
    return 1;
}

/* GBL 0x2c970: a unit without a profile's record takes &0xa6e38[class - 1] - class 1 (mechs) the mech table 0xa6884 (the
 * port's MAN_TABLE), every other class (vehicles, aircraft, hovercraft...) ONE row {0, 1, 0} (0xa696e): manoeuvre 0 only -
 * and a unit (of any class) whose controller +0xe8 (the MEK tonnage) is 1, the Elementals (ELE00STD / ELE00SPC), the jumper table 0xa6e78
 * -> 0xa69a4 (= profile 100's). The port had given every unit the mech table */
static const short CLASS_MAN[1][9] = { {0, 1, 0, 0, 0, 0, 0, 0, 0} };
void ai_set_class(ai_mind *m, int unit_class, int tons)
{
    m->mech_rules = unit_class == 1;
    if (m->man_table) return;   /* a profile's record (0x217b0) first */
    if (tons == 1) { m->man_table = GBL_MAN[0]; m->man_rows = 13; m->man_first = 7; }   /* any class (0x2cb3d) */
    else if (unit_class != 1) { m->man_table = CLASS_MAN; m->man_rows = 1; m->man_first = 0; }
}

/* 0x10020a30(n): jets with fuel and heat below n */
static int jets_ok(const ai_view *v, float n) { return v->can_jump && v->heat < n; }

/* GBL 0x2eb20 (and the same test inlined in 0x2cb80): a class 1 unit in contact (object +0xa8) whose reverse input +0x2f is
 * off, whose +0x194 is clear (jump_man) and whose manoeuvre +0x170 is not 10 - it backs off (10) / its manoeuvre ends */
static int contact_rule(const ai_mind *m, const ai_view *v)
{
    return m->mech_rules && v->contact && !m->reverse && !m->jump_man && m->man != 10;
}

/* the manoeuvre chooser (engine 0x1001f030). Returns -2 for "flee" (forced -2). */
static int choose_manoeuvre(ai_mind *m, const ai_view *v)
{
    int tries, level_lt4 = v->pilot_level < 4;   /* +0x19e bit 2 (0x1001ee30) */
    if (m->forced_man != -1) { int f = m->forced_man; m->forced_man = -1; return f; }
    /* GBL 0x2cb80 (class 1 only): in contact (object +0xa8), unless the reverse input +0x2f is on, +0x194 is set (the last
     * manoeuvre started was a jump: 4, 5, 9 or 11 - it stays set past their end until another starts) or the manoeuvre is
     * 10 - the port had backed away on any contact, also right after landing a jump against something */
    if (contact_rule(m, v)) return 10;
    if (m->mech_rules && v->target_not_unit) return 0;                            /* GBL 0x2cc41: +0x14a & 0x200 clear -> 0 */
    /* jump pre-check (class 1 only): heat < 20, level < 4, the target above (0x10020090: > 8 m), reachable (0x100207b0; GBL
     * 0x2dd50 / 0x2e450: the line to the target from the unit's own height blocked, from the target's height clear) */
    if (m->mech_rules && jets_ok(v, 20.0f) && level_lt4 && v->jump_reachable) {
        if (m->prev_man == 0) return 9;
        return ai_rand(m, 2) != 0 ? 8 : 0;
    }
    for (tries = 0; tries < 64; tries++) {
        int pick;
        if (m->man_table) {   /* GBL 0x2cb80: the unit's record (+0x1ac) - the first row matching wins (the base search took the last) */
            const short (*T)[9] = m->man_table;
            if (m->prev_man < 0) pick = T[ai_rand(m, (unsigned)(m->man_rows - m->man_first))][0];
            else {
                int row = -1, r;
                for (r = 0; r < m->man_rows; r++) if (T[r][0] == m->prev_man) { row = r; break; }
                if (row < 0) row = 0;
                pick = T[row][2 + ai_rand(m, (unsigned)T[row][1])];
            }
        } else
        if (m->prev_man < 0) pick = MAN_TABLE[ai_rand(m, 6)][0];                  /* 0x1001f0dd: rand(6) - rows 0-5 */
        else {
            int row = -1, r;
            for (r = 0; r < 12; r++) if (MAN_TABLE[r][0] == m->prev_man) row = r;
            if (row < 0) row = 0;
            pick = MAN_TABLE[row][2 + ai_rand(m, (unsigned)MAN_TABLE[row][1])];
        }
        if (m->prev_man == 4 && m->queue5) { m->queue5 = 0; return 5; }          /* +0x184 == 1: 4 then 5 */
        if (pick == 4) {
            if (!jets_ok(v, 20.0f) || !level_lt4) continue;                       /* re-roll the same row */
            if (v->twist_limit < 360.0f && fabsf(wrap180(v->enemy_bearing - v->heading)) > v->twist_limit) pick = 0;
        }
        if (pick == 3 && v->twist_limit < 10.0f) pick = 2;  /* GBL 0x2ce24 */
        if (pick == 5 && v->height <= 0.0f) pick = 0;      /* GBL 0x2ce3d: the unit has landed */
        return pick;
    }
    return 0;
}

static void start_manoeuvre(ai_mind *m, const ai_view *v, int man, int32_t now_tick)
{
    int32_t duration = 9100;   /* GBL 0x2ced0: now + 0x238c */
    m->man = man;
    m->jump_man = man == 4 || man == 5 || man == 9 || man == 11;   /* GBL 0x2ced0: +0x194 */
    m->man_ticks = 0;
    m->man_phase = 0;
    m->last_dist = 0;                                                           /* +0x19a = 0 */
    m->turn_jet = 0;   /* manoeuvre change resets the jets (0x1001f500 -> 0x100201b0) */
    m->reverse = 0;
    m->jet_side = 0;
    m->jet_back = 0;
    switch (man) {
    case 0: duration = (int32_t)(ai_rand(m, 5) + 8u) * 182; break;       /* (rand(5) + 8) x 0xb6 */
    case 1: duration = 3640; m->flank_face = 0; break;                  /* 0xe38 */
    case 3: m->weave = ai_rand(m, 2) ? 1.0f : -1.0f; m->weave_ticks = 0; break;
    case 4: duration = 910; m->throttle = 0; m->turn = 0; break;      /* 0x38e */
    case 5: m->last_dist = v->enemy_dist; break;                                /* 0x1001f290 case 5 -> 0x100208f0: +0x19a = distance */
    case 9: m->turn = 0; break;                                                 /* input +0xc = 0 */
    case 7: {   /* GBL 0x2ced0 case 7: slot 3 or 15 (rand(2) == 0) when the target is 40 m or more away, 4 or 12 (rand(2) ==
                 * 0) when closer, through 0x2d2f0 with the unit's OWN code (+4 | 0x200) and 10000: a point 100 m out round
                 * the unit itself in its own frame (0x2d350; z ahead) - 3 (x 100 m, z 50 m), 15 (x -50, z 100), 4 / 12
                 * (x +-100 m) - made an own point, the goal the first own point. The port had followed the 3Dfx
                 * DLL: a point on a 100 m circle round the TARGET's facing */
        int slot = v->enemy_dist >= 4000.0f ? (ai_rand(m, 2) == 0 ? 15 : 3) : (ai_rand(m, 2) == 0 ? 12 : 4);
        float px, pz;
        slot_point(v->self_x, v->self_z, v->heading, slot, 10000.0f, &px, &pz);
        own_add(m, px, pz);
        own_goal(m, -1);
        break;
    }
    case 8: m->reverse = 1; duration = (int32_t)(ai_rand(m, 11) + 10u) * 182; break;   /* (rand(11) + 10) x 0xb6 */
    case 10:   /* GBL 0x2cfd3: in contact (+0xa8) after a 10, the contact not a unit (object +0x7c == -1): 0x2d8 ticks and the
                * reverse flag +0x2f NOT set (the last 10 cleared it, 0x2d1b0); else reverse for 0x5b0 */
        if (m->prev_man == 10 && v->contact && !v->contact_unit) duration = 728;
        else { m->reverse = 1; duration = 1456; }
        break;
    case 11:   /* GBL 0x2ced0 case 0xb: 0x16c ticks; +0x17e 0 or 2 -> the left jet (+0x1e), else the forward jet (+0x20) */
        duration = 364; m->turn = 0;
        if (m->dodge_fwd) { m->jet_side = 0; m->jet_forward = 1; } else m->jet_side = -1;
        break;
    case 12: duration = 18200; m->flank_retarget = 0; own_square(m, v); break;   /* 0x4718; 0x23740 */
    default: break;
    }
    m->man_deadline = now_tick + duration;
}

/* GBL 0x2d1b0 (a manoeuvre ends - and the attack state's exit, 0x22d90): 1 its own points dropped (0x236d0) and its slot
 * freed; 7 and 12 their own points dropped; the reverse / jets inputs off */
static void end_manoeuvre(ai_mind *m, int *flank_slots)
{
    if (m->man == 1) {
        ai_guard_drop(m);
        if (m->flank_slot >= 0 && flank_slots) flank_slots[m->flank_slot]--;
    } else if (m->man == 7 || m->man == 12) ai_guard_drop(m);
    m->flank_slot = -1;
    m->prev_man = m->man;
    m->man = -1;
    m->reverse = 0;   /* 0x1001f500: 8 / 10 clear +0x2f */
    m->jet_side = 0;
    m->jet = 0; m->jet_forward = 0; m->jet_back = 0;   /* 0x1001f500: the jets off (0x100201b0(0)), 5 / 11 +0x20 / +0x21 = 0 */
    m->man_phase = 0;
}

void ai_leave_attack(ai_mind *m, int *flank_slots)
{
    /* GBL 0x22e19 ends the manoeuvre and clears the attack's controls. */
    if (m->man >= 0) end_manoeuvre(m, flank_slots);
    m->turn = 0;
    m->twist_demand = 0;
    m->pitch_demand = 0;
    m->fall_jet = 0;
    m->wants_fire = 0;
}

/* GBL 0x24a30: every 0x40 ticks (0x20 with the throttle input non-zero) input +4 += 5 degrees the way +0x17e says (0: -5),
 * which turns round once |+4| > 45; the due time +0x176 is first pulled in to now + the interval. sweep_ticks = the ticks
 * still to wait (+0x176 - now) */
static void patrol_sweep(ai_mind *m, float thr, float ticks)
{
    float iv = thr != 0.0f ? 32.0f : 64.0f;
    m->sweep_ticks -= ticks;
    if (m->sweep_ticks > iv) m->sweep_ticks = iv;
    if (m->sweep_ticks <= 0.0f) {
        m->torso += 5.0f * (float)m->sweep_dir;
        if (fabsf(m->torso) > 45.0f) m->sweep_dir = -m->sweep_dir;
        m->sweep_ticks = iv;
    }
}

/* GBL 0x2e9f0: manoeuvre 1's slot (8-way; x 2 the 16-way +0x17e) from the unit's bearing off the target's facing, rel:
 * the sector ((rel + 360) % 360) / 45 rounded half up (8 -> 0); in front (0) a side at random (r2 = rand(2), only here: 0 -> 6,
 * else 2), the other one when taken - by the ATTACKER's own counters (param_1 + 0x1a0); 1 -> 3, 7 -> 5; 2-4 the first free of
 * 2, 3, 4 (else 4); 5-6 the first free of 6, 5, 4 (else 4) - the target's counters (tgt; NULL = none taken) */
static int flank_pick(ai_mind *m, float rel, int r2, const int *own, const int *tgt)   /* r2 -1: ai_rand */
{
    int sector = (int)floorf(fmodf(rel + 360.0f, 360.0f) / 45.0f + 0.5f), slot, k2;
    if (sector > 7) sector = 0;
    if (sector == 0) {
        if (r2 < 0) r2 = (int)ai_rand(m, 2);
        slot = r2 == 0 ? 6 : 2;
        if (own && own[slot]) slot = slot == 2 ? 6 : 2;
    } else if (sector == 1 || sector == 7) slot = sector == 1 ? 3 : 5;
    else if (sector <= 4) {
        slot = 4;
        for (k2 = 2; k2 <= 4; k2++) if (!tgt || !tgt[k2]) { slot = k2; break; }
    } else {
        slot = 4;
        for (k2 = 6; k2 >= 4; k2--) if (!tgt || !tgt[k2]) { slot = k2; break; }
    }
    return slot;
}

/* closing speed (0x100208f0): (previous distance - distance) / ticks, cm/tick; +0x19a = 0 at a start */
static float closing(ai_mind *m, float d, float ticks)
{
    float c = ticks > 0 ? (m->last_dist - d) / ticks : 0;
    m->last_dist = d;
    return c;
}

/* one attack manoeuvre step (engine 0x1001ea40 / 0x1001f950...): sets the throttle range R
 * (R < 0 = full throttle) and switches manoeuvres when one finishes */
static int attack_manoeuvre(ai_mind *m, const ai_view *v, float ticks, int32_t now_tick, float *R, float *dist, int *finished)
{
    int done = 0, jumping, was_jet = m->jet;
    float d = v->enemy_dist;
    m->jet = 0;
    m->jet_forward = 0;
    m->jet_back = 0;
    if (m->man < 0) {
        int c = choose_manoeuvre(m, v);
        if (c == -2) {   /* forced -2 (0x1001f030): flee the target, +0x152 = 1 (no further targeting) */
            m->fled = 1; m->state = AI_FLEE; m->target = 0; m->man = -1;
            *R = 1e9f;
            return 0;
        }
        /* GBL 0x2c94f enters a manoeuvre and returns. It runs the
         * manoeuvre's movement and fire logic on the next update. */
        start_manoeuvre(m, v, c, now_tick);
        return 0;
    }
    m->man_ticks += ticks;
    switch (m->man) {
    case 0:
        if (m->engage_range > 0) {   /* GBL 0x2d4e0: R = +0x1a8; up to 150 m the 45 m rule, beyond it: inside R -> 10 (it backs off) */
            *R = m->engage_range;
            if (m->engage_range < 15001.0f) { if (d <= 4499.0f) m->forced_man = 10; }
            else if (d < m->engage_range) m->forced_man = 10;
            break;
        }
        *R = 15000.0f; if (d < 4500.0f) m->forced_man = 10; break;   /* 0x1001f950: under 45 m -> 10 */
    case 1: {   /* flank (0x1001f9d0): move to the slot point, re-pick every 543 ticks */
        m->flank_retarget -= ticks;
        if (m->flank_slot < 0 || m->flank_retarget <= 0) {
            /* 0x1001ea8e: every 0x21f ticks the slot's point is placed again round the target as it stands now
             * (0x1001f630 -> 0x1001f6b0); the slot itself is chosen once, when the manoeuvre starts (+0x184 = -1 ->
             * 0x10020d00), and kept. GBL 0x2c590 case 1: first the unit's own points are dropped (0x236d0), then the
             * slot's point is made an own point (0x2d2f0) and the goal is the FIRST own point (0x238b0(0x100)) - one left
             * over from patrol or an earlier manoeuvre before the new one */
            ai_guard_drop(m);
            if (m->flank_slot < 0) {
                float rel = wrap180(atan2f(v->self_x - v->enemy_x, v->self_z - v->enemy_z) * 180.0f / 3.14159265f - v->enemy_heading);
                int slot = flank_pick(m, rel, -1, v->own_flank, v->flank_slots);
                if (v->flank_slots) v->flank_slots[slot]++;
                m->flank_slot = slot;
            }
            m->flank_retarget = 546.0f;   /* GBL 0x2c639: + 0x222 */
            {   /* the 16-way table 0x1024cd70 at slot x 2: (x, z) = 15000 / (f_x, f_z) in the target's frame (0 -> 0):
                 * the eight directions on a square - the diagonals 212 m out, the sides 150 m */
                static const float FX[8] = {0, 1, 1, 1, 0, -1, -1, -1}, FZ[8] = {1, 1, 0, -1, -1, -1, 0, 1};
                float a = v->enemy_heading * 3.14159265f / 180.0f, lx = 15000.0f * FX[m->flank_slot], lz = 15000.0f * FZ[m->flank_slot];
                m->flank_x = v->enemy_x + cosf(a) * lx + sinf(a) * lz;
                m->flank_z = v->enemy_z - sinf(a) * lx + cosf(a) * lz;
                own_add(m, m->flank_x, m->flank_z);
                own_goal(m, -1);
            }
        }
        {   /* 0x1001f9d0: +0x184 = 0 - steer for the slot (throttle 0x100134c0 with R 4000: none within 40 m); once the
             * throttle is none and the target is more than 5 deg (0x10247528, double) off the legs, +0x184 = 1: steer for
             * the TARGET, stepping round at 1/640 (0x1001f910) while more than 5 deg off, else standing - until the slot
             * is more than 45 m away (0x458ca000; a re-picked slot every 0x21f ticks) */
            float fx = m->flank_x - v->self_x, fz = m->flank_z - v->self_z, fd = sqrtf(fx * fx + fz * fz);
            if (m->flank_face && fd > 4500.0f) m->flank_face = 0;
            if (!m->flank_face && fd < 4000.0f && fabsf(wrap180(v->enemy_bearing - v->heading)) > 5.0f) m->flank_face = 1;
            if (m->flank_face) { *R = 1e9f; break; }   /* the caller steers for the target: no throttle, 10 % past 5 deg */
        }
        *R = 4000.0f;
        *dist = -1.0f;   /* tell the caller to steer to the flank point */
        break;
    }
    case 2: case 3: {   /* 0x1001faf0: done within max(1, closing cm/tick x 0.12987) x 80 m (0x100208f0) */
        float k = closing(m, d, ticks) * (65536.0f / 500000.0f);   /* GBL 0x2d6b0: (closing << 16) / 500000 (the DLL 1 / 7.7) */
        *R = 5500.0f;
        if (k < 1.0f) k = 1.0f;
        if (d <= k * 8000.0f) done = 1;
        if (m->man == 3) {
            m->weave_ticks += ticks;
            if (m->weave_ticks >= 546.0f) { m->weave_ticks = 0; m->weave = -m->weave; }   /* GBL 0x2c727: + 0x222 */
        }
        break;
    }
    case 4:   /* stand and jet straight up 20 m (0x1001fdd0) */
        if (m->man_ticks <= ticks) m->jump_from = v->height;
        *R = 1e9f; m->jet = 1;
        if (v->height >= m->jump_from + 2000.0f) { m->jet = 0; done = 1; }
        break;
    case 9: {   /* 0x1001fcc0 */
        *R = 10000.0f;
        /* GBL 0x2d8c0 lifts while the target remains above the obstruction.
         * The transition releases the jets. Phase 1 steers for 0xb6 ticks. */
        if (m->man_phase == 0) {
            if (v->can_jump && v->heat < 40.0f && v->los_blocked_low) { m->jet = 1; break; }   /* 0x10020a30(40) */
            m->man_phase = 1; m->man_ticks = 0;
            if (v->can_jump && v->heat < 20.0f && ai_rand(m, 4) == 0) m->forced_man = 5;  /* 0x10020a30(20) */
        } else if (m->man_phase == 1) {
            if (m->man_ticks > 182.0f) m->man_phase = 2;   /* + 0xb6 */
            else m->jet = 1;
        } else {
            /* GBL 0x2ddc0 brakes below 200 m. It holds the last jet input
             * between the two descent speed thresholds. */
            m->jet = was_jet;
            if (v->has_jet_thrust && v->jet_fuel >= 0 && v->centre_y < 20000) {
                if (v->vertical_velocity <= -899860) m->jet = 1;
                else if (v->vertical_velocity > -793993) m->jet = 0;
            }
            done = v->height <= 0;
        }
        break;
    }
    case 5: {   /* 0x1001fe30, after 4 or 9 (in the air): the legs not steered, the throttle held (no 0x10013600 /
                 * 0x100134c0). Done (0x1001ea40 case 5) on the ground (object +0x78) or in contact (+0xa4), with the tank
                 * under 1 tick (+0xc0 < 1), or when 0x10020a30(40) fails. Beyond 10 m the jets fire (0x100201b0(1)) with
                 * the FORWARD (+0x20) or the BACKWARD (+0x21) jet, never neither (0x100208e0: +0x21 = !+0x20) - a
                 * directional jet gives no lift (0x10019310), so the unit glides. b = 1 when the target's bearing off
                 * the legs is beyond the twist limit (+0xe0) but under 3 x it (0x10247548); forward = b while closing
                 * faster than 36 cm/tick (9 within 60 m: 0x45bb8000), else !b - i.e. ahead and closing fast: brake;
                 * ahead and not closing: thrust at it. Inside 10 m: jets off, +0x20 / +0x21 = 0, +0x180 + 1 if they
                 * were firing. The port had read the flag as "ahead", leaving neither jet while not closing: the jets
                 * then lifted it straight up for the whole manoeuvre (250 m in PLUM / FUCH) */
        int done0 = v->height <= 1.0f || v->contact;
        *R = 1e9f;
        if (m->man_phase == 2) { done = done0; break; }
        if (d > 1000.0f) {   /* +0xc0 > 0x447a0000 */
            float off = fabsf(wrap180(v->enemy_bearing - v->heading)), lim = v->twist_limit;
            int b = off > lim && off < lim * 3.0f;
            float cl = closing(m, d, ticks);
            int fwd = cl > (d > 6000.0f ? 36.0f : 9.0f) ? b : !b;
            m->jet = 1; m->jet_forward = fwd; m->jet_back = !fwd;
            if (!jets_ok(v, 40.0f)) done0 = 1;
        } else if (was_jet) m->man_phase++;
        if (v->jet_fuel < 1.0f) done0 = 1;
        done = done0;
        break;
    }
    case 6:   /* 0x1001fb90: charge at full throttle; within 20 m (+0xc4 <= 2000.0) input +0x43 = 1 - the self-destruct. GBL
               * 0x2d7a0: +0xc4 < 0x7d1 - the 3D distance (0x2aee0); the port had taken the horizontal one */
        *R = -1.0f;
        if ((v->enemy_dist3 > 0.0f ? v->enemy_dist3 : d) < 2001.0f) { done = 1; m->self_destruct = 1; }
        break;
    case 7: {   /* 0x1001fc40: to the slot point (R 30 m), done within 30 m of it */
        float fx = m->flank_x - v->self_x, fz = m->flank_z - v->self_z;
        *R = 3000.0f;
        *dist = -1.0f;
        if (sqrtf(fx * fx + fz * fz) <= 3000.0f) done = 1;
        break;
    }
    case 8:  *R = -1.0f; if (v->contact) done = 1; break;   /* 0x1001fc00: full reverse, ends on contact (+0xa4) */
    case 10: *R = -1.0f; break;                              /* 0x1001ff70: full reverse until the time limit */
    case 11: *R = 0; m->jet = 1; break;                      /* 0x1001fe10: sidestep on the jets, 362 ticks */
    case 12: {   /* GBL 0x2dc90: fire at the target (+0x14a) while walking round the own points of 0x23740 (+0x148, throttle
                  * 0x22bd0 with R 30 m, 0x22ce0); every 0x5b0 ticks (+0x17a, 0 at the start: the first tick too), with the
                  * target beyond 150 m, the points are dropped (0x236d0) and four made round it where it is now; within
                  * 30 m (+0xc0 < 0xbb9) of the goal, the goal is the next own point (0x238b0). Ends on its time limit
                  * 0x4718 (0x2dc90 returns 0). No unit's manoeuvre record lists 12 and nothing forces it (+0x172 is
                  * written 4 / 5 / 6 / 10 / 11 / -2 only): never chosen in GBL - ported for completeness. The port had
                  * closed on the target to 30 m */
        float fx, fz;
        m->flank_retarget -= ticks;
        if (m->flank_retarget < 0) {
            if (d > 15000.0f) { ai_guard_drop(m); own_square(m, v); }
            m->flank_retarget = 1456.0f;
        }
        *R = 3000.0f;
        *dist = -1.0f;
        fx = m->flank_x - v->self_x; fz = m->flank_z - v->self_z;
        if (sqrtf(fx * fx + fz * fz) < 3001.0f) own_goal(m, m->goal_pt);
        break;
    }
    default: done = 1;
    }
    if (*dist >= 0) *dist = d;
    /* out of weapons (0x1001ea40 -> 0x10020880): a unit with a top speed (controller +0x88 != 0), unless jumping or in 6 */
    jumping = m->man == 4 || m->man == 5 || m->man == 9 || m->man == 11;   /* +0x196 */
    if (v->moving && v->out_of_weapons && !jumping && m->man != 6 && m->forced_man == -1) {
        if (ai_rand(m, 4) != 0 && m->prev_man != 5 && jets_ok(v, 40.0f)) { m->forced_man = 4; m->queue5 = 1; }   /* +0x184 = 1 */
        else {
            unsigned r2 = ai_rand(m, 2);
            m->forced_man = r2 == 0 ? -2 : 6;
            if (v->pilot_level >= 2) m->forced_man = -2;   /* +0x19e bit 0x20: level 1 mechs only charge */
        }
    }
    /* GBL 0x2c590 -> 0x2eb20: a class 1 unit in contact ends its manoeuvre unless reversing, jumping (+0x194) or in 10 */
    if (contact_rule(m, v)) done = 1;
    *finished = done || (m->man_deadline && now_tick >= m->man_deadline) || m->forced_man != -1;
    return 1;
}

static int program_allows(const ai_library *lib, const ai_mind *m, int state)
{
    int s, i;
    for (s = 0; s < 3; s++) {
        const ai_program *g;
        if (m->progs[s] < 0) continue;
        g = &lib->progs[m->progs[s]];
        for (i = 0; i < g->state_count; i++) if (g->states[i] == state || g->states[i] == -1) return 1;
    }
    return 0;
}

int ai_allows(const ai_library *lib, const ai_mind *m, int state) { return program_allows(lib, m, state); }

/* GBL 0x2e7ed onward resolves the target's reaction after a launch warning.
 * Its current manoeuvre must be other than 4. Jets with heat < 65 (0x2e6d0(0x41))
 * and rand(3) != 0 give the dodge direction from the shooter's quadrant
 * off the target's heading (0x233f0: (bearing - heading + 360) % 360, / 90): +0x17e = ((q + 1) % 4) * 4; a 50 m probe
 * (0x2e230 + 0x1c640), one side at random then the other: clear -> manoeuvre 11 at once. Otherwise, if its manoeuvre
 * is 0 and its pilot level <= 3 (+0x19c bit 1), manoeuvre 4 (the jump). */
void ai_missile_warning_gbl(ai_mind *m, const ai_view *v, float shooter_rel, int (*side_free)(void *ctx, int side), void *ctx,
                            unsigned (*roll)(void *ctx, unsigned limit), void *roll_ctx)
{
    int side, k, q;
    float r;
    if (m->man == 4 || m->forced_man == 4 || m->state != AI_ATTACK) return;
    if (!jets_ok(v, 65.0f)) return;
    if (roll(roll_ctx, 3) != 0) {
        r = fmodf(shooter_rel + 360.0f, 360.0f);
        q = (int)(r / 90.0f) & 3;
        side = roll(roll_ctx, 2) == 0 ? 1 : -1;
        for (k = 0; k < 2; k++, side = -side)
            if (!side_free || side_free(ctx, side)) {
                m->forced_man = 11;
                m->dodge_fwd = ((q + 1) % 4) * 4 != 0;   /* 0x2ced0: +0x17e 0 / 2 -> left, else forward */
                return;
            }
    }
    if ((m->man == 0 || m->man < 0) && m->forced_man == -1 && v->pilot_level <= 3) m->forced_man = 4;
}

/* GBL 0x2e600 runs after steering and obstacle probing. The jet input
 * keeps its previous value while airborne or following an obstacle. */
static int turn_jet_input(const ai_mind *m, const ai_view *v, int avoiding, float bearing)
{
    if (v->height > 0.0f || avoiding || v->pilot_level >= 4 || m->man == 10) return m->turn_jet;
    if (fabsf(bearing) >= v->twist_limit) return m->turn_jet || jets_ok(v, 20.0f);
    return m->jump_man && m->turn_jet;
}

int ai_step(const ai_library *lib, ai_mind *m, const ai_view *v, int32_t frame_ticks, int32_t now_tick)
{
    int s, i, k, fired = 0, finish_manoeuvre = 0, active_manoeuvre = -1;
    const int old_state = m->state;
    const float ticks = (float)frame_ticks;
    m->c7_fired = 0;
    m->entered = 0;
    /* rules for the current state, order program first (engine collects slot 2, 1, 0); the first rule whose action
     * commits ends the pass (0x10011d20 returns 1 -> no movement this tick, 0x10011c50) */
    for (s = 2; s >= 0 && !fired; s--) {
        const ai_program *g;
        if (m->progs[s] < 0) continue;
        g = &lib->progs[m->progs[s]];
        for (i = 0; i < g->state_count && !fired; i++) {
            if (g->states[i] != m->state) continue;
            for (k = 0; k < g->rule_count[i] && !fired; k++) {
                const ai_rule *r = &g->rules[g->first_rule[i] + k];
                if (r->cond == 0) continue;
                if (m->event_cond == r->cond) m->event_cond = 0;           /* posted event: bypass the condition */
                else if (!condition(m, r, v)) continue;
                m->rule_fired = 0;
                if (!action(m, r)) { if (m->rule_fired) fired = 1; continue; }   /* a pop changed the state */
                fired = 1;
                m->entered = 1; m->entered_from = m->state;                 /* 0x10013e00: exit + entry, even into the same state */
                if (r->cond == 3 && m->to_navref) m->nav_ok = 0;            /* 0x10014f60: the nav reached is released */
                if (r->cond == 7) m->c7_fired = 1;                          /* ref2 0x25: the condition's pick */
                int next = r->next_state;
                const int allowed = program_allows(lib, m, next);
                /* GBL 0x21cc0 requests an unpushed transition. 0x2365f
                 * drops the saved state even when re-entering the same state. */
                if (allowed) m->counter = 0;
                /* GBL 0x2366f: a leader told to follow its own leader enters idle. */
                if (next == AI_FOLLOW && r->ref == 0x2201 && v->is_leader) next = AI_IDLE;
                if (allowed && next == AI_IDLE) m->throttle = 0;   /* GBL 0x23064 */
                if (allowed && next != m->state) {
                    int from = m->state;
                    m->state = next;
                    if (m->state == AI_TARGET || m->state == AI_ATTACK) m->target = 1;
                    else if (m->state != AI_GODIRECT) m->target = 0;
                    if (m->state == AI_GODIRECT && r->cond_ref == 0x2101 && r->ref == 0x25) { m->to_navref = 1; m->target = 0; }
                    if (from == AI_TARGET && m->state == AI_GODIRECT) m->target = m->to_navref ? 0 : m->target;
                    if (m->state == AI_TARGET) {   /* entry 0x10013790 case 2: next fire decision rand(10) x 18 ticks on (GBL
                                                    * 0x22ef0 case 2: +0x156 = now + rand(10) x 0x12; the 3D editions' x 22
                                                    * is the later decisions' step, 0x16 in GBL 0x2eb60 too); leaving patrol (7) with
                                                    * no nav assigned, a 30 m nav point here (0x1001cab0) */
                        m->next_fire_tick = now_tick + (int32_t)(ai_rand(m, 10) * 18u);
                        if (from == AI_PATROL && v->unit_led && !m->nav_ok) { m->nav_ok = 1; m->nav_x = v->self_x; m->nav_z = v->self_z; }
                    }
                }
            }
        }
    }
    m->rule_fired = fired;
    if (m->state != AI_GODIRECT) m->to_navref = 0;
    if (!v->has_enemy && (m->state == AI_TARGET || m->state == AI_ATTACK) && !fired) {
        if (m->counter) ai_restore_assignment(m);
        else {
            m->entered = 1; m->entered_from = m->state; m->state = m->prev_state; m->target = 0;
        }
    }
    if (m->state != AI_ATTACK && (old_state == AI_ATTACK || m->man >= 0)) ai_leave_attack(m, v->flank_slots);
    if (m->state != AI_ATTACK) m->jet = 0;
    m->wants_fire = 0;
    if (fired) return -1;   /* inputs hold (0x10011c50: the state's movement runs only when no rule fired) */
    if (m->state == AI_IDLE) return -1;   /* GBL 0x227d0 clears the target distance and leaves controls alone. */

    /* movement per state (engine 0x100130f0) */
    {
        float want = v->heading, dist = 0, R = 10000.0f, thr = 0, err, turn0;
        int moving = 1, full_attack = 0, engaged, steer_during_jump = 0;
        switch (m->state) {
        case AI_TARGET:
            if (!v->has_enemy) { moving = 0; break; }
            want = v->enemy_bearing; dist = v->enemy_dist; R = 10000.0f;
            break;
        case AI_ATTACK:
            if (!v->has_enemy) { moving = 0; break; }
            want = v->enemy_bearing; dist = v->enemy_dist;
            steer_during_jump = m->man == 9 && m->man_phase == 1;
            if (!attack_manoeuvre(m, v, ticks, now_tick, &R, &dist, &finish_manoeuvre)) return -1;
            active_manoeuvre = m->man;
            if (dist < 0) {   /* manoeuvres 1 / 7: steer to the slot point */
                float fx = m->flank_x - v->self_x, fz = m->flank_z - v->self_z;
                dist = sqrtf(fx * fx + fz * fz);
                want = atan2f(fx, fz) * 180.0f / 3.14159265f;
            }
            if (R < 0) { R = 10000.0f; full_attack = 1; }
            break;
        case AI_FLEE:
            want = v->has_enemy ? v->enemy_bearing + 180.0f : v->heading; dist = 1e9f; break;
        case AI_GODIRECT:
            if (m->to_navref && v->navref_ok) { want = v->navref_bearing; dist = v->navref_dist; R = v->navref_radius >= 100 ? v->navref_radius : 10000.0f; break; }
            if (m->target && v->has_enemy) { want = v->enemy_bearing; dist = v->enemy_dist; R = 10000.0f; break; }
            if (!v->has_goal) { moving = 0; break; }
            want = v->goal_bearing; dist = v->goal_dist; R = v->goal_radius >= 100 ? v->goal_radius : 10000.0f; break;
        case AI_FOLLOW: case AI_RECON: case AI_PATROL:
            if (!v->has_goal) { moving = 0; break; }
            want = v->goal_bearing; dist = v->goal_dist; R = v->goal_radius >= 100 ? v->goal_radius : 10000.0f; break;
        default:
            moving = 0;
        }
        /* patrol / scouting torso sweep (GBL 0x24a30, called first by the state handler 0x22800 for states 5-8 - moving
         * or not, with the throttle input of the last tick - sweeps only a class 1 unit's torso: unit +0 == 1, a tank's
         * turret or a turret stays put). The port swept only while moving, on accumulated ticks (stepping at once when the
         * interval shortened) */
        if (m->state >= AI_FOLLOW && m->state <= AI_GODIRECT && m->mech_rules) patrol_sweep(m, m->throttle, ticks);
        else m->torso = 0;
        /* the torso: aimed at the target while engaged (0x100231a0 writes input +4 = the bearing off the legs,
         * +0 = -elevation, 0x100135a0 / 0x100135d0: clamped to +-180 / +-60); patrol sweep otherwise (0x10014ff0) */
        engaged = (m->state == AI_TARGET || m->state == AI_ATTACK || (m->state == AI_GODIRECT && m->target)) && v->has_enemy;
        if (engaged) {
            float aim = wrap180(v->enemy_bearing - v->heading);
            /* GBL 0x22c70 and 0x22ca0 quantize the two input angles to
             * 1024 steps per 180 and 60 degrees, respectively. */
            int yaw_input = (int)(aim * 65536.0f) / 0x2d00;
            int pitch_input = (int)(v->enemy_elev * 65536.0f) / 0xf00;
            if (pitch_input > 1024) pitch_input = 1024;
            if (pitch_input < -1024) pitch_input = -1024;
            m->twist_demand = (float)(yaw_input * 0x2d00) / 65536.0f;
            m->pitch_demand = (float)(pitch_input * 0xf00) / 65536.0f;
            /* fire decision (GBL 0x2eb60): when +0x156 is due, r = rand(+0x154) sets the next decision r x 22 ticks on;
             * fires only with the LAGGED twist within 10 deg of the bearing, r == 0, a target other than the player
             * passing rand(3) == 0 too. (+0x158 = max(GPS skill, 1) + 1, 0x10012000.) No range test here: 0x100232b0
             * (combat_ai_fire) checks each weapon's window. */
            if (m->next_fire_tick <= now_tick) {
                float aim_error = aim - m->twist;
                /* The full-turn servo normalizes its stored angle at +/-180. */
                if (v->twist_limit >= 360.0f) aim_error = wrap180(aim_error);
                unsigned r = ai_rand(m, (unsigned)(v->skill > 0 ? v->skill : 1) + 1u);
                m->next_fire_tick = now_tick + (int32_t)(r * 22u);
                if (fabsf(aim_error) < 10.0f && (v->enemy_is_player || v->no_fire_roll || ai_rand(m, 3) == 0) && r == 0) m->wants_fire = 1;
            }
        } else {
            m->twist_demand = (m->state >= AI_FOLLOW && m->state <= AI_GODIRECT && m->mech_rules) ? m->torso : 0;
            m->pitch_demand = 0;
        }
        /* GBL 0x22800 (the handler of states 1, 2, 4-10; table 0xa64ac) for a state with no case in its jump table 0x227e0
         * (1, 9, 10): a computer-run unit (+0x10 == 2) gets throttle input 0x333 and nothing else - the leg input +0xc and
         * the reverse flag stay as they were. No AIT rule (MW2.PRJ: next states 0, 2, 3, 5, 7, 8, 10, 11, -1), node kind
         * (0x24963: 2, 7, 8, 4, 0), order (0x19b38..: 2, 3, 5, 7, 8, 11) or node assignment (0x23e55: 10, 11, 5) enters 1 or
         * 9; in 10 the unit is powered down and the drive (0x2840d; msim unit_up) zeroes the input again */
        if (m->state == AI_AVOID || m->state == 9 || m->state == AI_REST) { m->throttle = 819.0f / 1024.0f; return -1; }
        if (!moving) { m->throttle = 0; m->turn = 0; m->reverse = 0; return -1; }
        /* steering 0x10013600 */
        turn0 = m->turn;   /* as the manoeuvre left it (a start may have zeroed it) */
        err = wrap180(want - v->heading);
        m->turn = (float)ai_nav_turn((int32_t)lrintf(err * 65536.0f)) / 65536.0f;   /* GBL 0x22ce0 (base DOS 0x229e0), from 0x2c7f2 / 0x2d512..0x2d6d8: whole degrees */
        if (m->state == AI_ATTACK && m->man == 3) m->turn += 450.0f * m->weave;
        if (m->state == AI_ATTACK && m->man == 11) m->turn = 0;            /* 0x1001f290 case 11: +0xc = 0 */
        /* in attack only the manoeuvre handlers steer (0x100130f0 has no state-3 case): 4 (0x1001fdd0), 5 (0x1001fe30), 11
         * (0x1001fe10) and 9 outside phase 1 (0x1001fcc0) do not, nor a tick without a manoeuvre (one just ended,
         * 0x1001f500): the leg input +0xc stays as it was (4 / 9 / 11 zero it at the start, 0x1001f290; 5 keeps the last
         * manoeuvre's) */
        if (m->state == AI_ATTACK && (m->man < 0 || m->man == 4 || m->man == 5 || (m->man == 9 && !steer_during_jump))) m->turn = turn0;
        /* throttle 0x100134c0 (3Dfx floats, full = 1/64) in the DOS edition's integers (DOS 0x228d0, input +8 with full =
         * 0x400): 0x400 beyond 2 R, 0x333 (819 / 1024) from R, else 0; turning harder than 45 (|turn| >> 16 > 0x2d):
         * (0x4000000 - chop(|turn| x 2/3)) >> 16, at least 0x66 (102 / 1024); halved (>> 1) above 65 heat (heat >> 16 >
         * 0x41); under 0x66 -> 0. The 3Dfx floats (0.8 / 0.1 of full, heat > 65.0) differ by under 0.4 % */
        {
            int ti;
            /* GBL: the turn rule reads the leg input +0xc as it stands when 0x22bd0 runs - the state handler (2, 5-8:
             * 0x22857 / 0x228c1 / 0x228f5) and manoeuvres 0 (0x2d4e0), 7 (0x2d850) and 12 (0x2dc90) call it BEFORE the
             * steering 0x22ce0 writes this tick's turn (the last tick's turn counts); 1 (0x2d590), 2 / 3 (0x2d6b0) and 6
             * (0x2d7a0) after it - 3 before its weave is added (0x2c590 case 3). Manoeuvres 8 and 10 (0x2c590 case 8,
             * 0x2dc40) write 0x400 themselves: no turn or heat rule. The port had used this tick's turn everywhere (the
             * weave included) and halved 8 / 10's reverse above 65 heat */
            float tt = m->turn;
            int before = m->state != AI_ATTACK || m->man == 0 || m->man == 7 || m->man == 12;
            if (before) tt = turn0;
            else if (m->man == 3) tt = m->turn - 450.0f * m->weave;
            if (dist > 2.0f * R) ti = 0x400;
            else if (dist >= R) ti = 0x333;
            else ti = 0;
            if (full_attack) ti = 0x400;
            if (ti != 0 && (int)(fabsf(tt) * 65536.0f) >> 16 > 0x2d) {
                ti = (0x4000000 - (int)((double)(int)(fabsf(tt) * 65536.0f) * (2.0 / 3.0))) >> 16;
                if (ti < 0x66) ti = 0x66;
            }
            if ((int)v->heat > 0x41) ti >>= 1;
            if (ti < 0x66) ti = 0;
            if (m->state == AI_ATTACK && (m->man == 8 || m->man == 10)) ti = 0x400;
            thr = (float)ti / 1024.0f;
            /* 4, 5, 9 and 11 do not call 0x100134c0: input +8 holds as it was (4 zeroes it at the start, 0x1001f290) - not
             * re-scaled by the turn or heat rules each tick (the port had halved a held throttle every tick above 65 heat) */
            if (m->state == AI_ATTACK && (m->man == 11 || m->man == 4 || m->man == 5 || m->man == 9)) thr = m->throttle;
        }
        /* 0x1001f910 (manoeuvres 0 / 1): no throttle but more than 5 deg off -> 1/640 = 10% of full to step round (DOS
         * 0x2d1c0 / 0x2d200: 0x66 = 102 / 1024) */
        if (m->state == AI_ATTACK && (m->man == 0 || m->man == 1) && thr <= 0 && fabsf(err) > 5.0f) thr = 102.0f / 1024.0f;
        if (m->state == AI_FLEE) thr = 1.0f;
        const float throttle0 = m->throttle;
        m->throttle = thr;
        if (active_manoeuvre >= 0 && (m->man <= 3 || m->man == 7 || m->man == 8 || m->man == 12)) {
            int avoiding = v->avoiding;
            if (v->attack_avoid && m->man != 8) avoiding = v->attack_avoid(v->avoid_context, m, want, turn0, throttle0);
            const float jump_bearing = m->man == 1 && m->flank_face ?
                atan2f(m->flank_x - v->self_x, m->flank_z - v->self_z) * 180.0f / 3.14159265f : want;
            m->turn_jet = turn_jet_input(m, v, avoiding, wrap180(jump_bearing - v->heading));
            if (m->turn_jet) m->jet = 1;
        }
        /* GBL 0x2c590 completes the handler before ending the manoeuvre. */
        if (finish_manoeuvre) end_manoeuvre(m, v->flank_slots);
    }
    return active_manoeuvre;
}
