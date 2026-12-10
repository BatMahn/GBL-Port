/* msim.c - see msim.h. */
#include "msim.h"
static unsigned rnd_ms(unsigned *x);
/* the start-up's length (GBL MW2.EXE 0x27b05 case 0 at 0x284ea, the turret controller's at 0x2f255): state 1 until
 * now + 0x444 + rand(0x16c) ticks (0x4af60: a table value % 0x16c), 6.0-8.0 s. The 3D editions' 0x43e + rand(0x16a) is
 * not GBL's */
static unsigned startup_ticks(msim *s);
static unsigned dos_roll(void *context, unsigned limit);
static void ams_burst(void *context, const combat_unit *unit, const combat_weapon *weapon);
static void on_location_lost(void *context, const combat_unit *unit, int location);
static mech3d *player_hull(msim *s);
static int pose_unit_lod(msim *s, int actor, int repr);
static int32_t sim_ticks(const msim *s);
static int32_t target_fire_deadline(msim *s);
enum { START_PENDING = -1, TURRET_SHUTDOWN = -2 };
static float startup_ready_at(int32_t now, unsigned delay)
{
    /* GBL 0x285a8 waits through the deadline itself. */
    const int64_t ready_tick = (int64_t)now * 182 / 1000 + delay + 1;
    return (float)((ready_tick * 1000 + 181) / 182);
}
#include "fx.h"
#include "wtable.h"   /* GBL: the weapon table's extra fields (sim_wx) */
#include "datapath.h"
#include "dos_trig.h"
#include "sfx.h"

#include <math.h>
#include "simmath.h"   /* (atan2f the same on every build) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <limits.h>

#define DOS_LARGE_CONTACT_RADIUS 5000.0f

#include "bwd.h"

static float g_block_n[3] = {0, 1, 0};   /* see refuse() */
static const char *g_block_what;   /* TEST ONLY (MW2_BLOCK_TRACE): what refused the last step */
#define MSIM_CONTACT_HOLD 10   /* 1/30 s moves without a touch before contact mode ends (sliding round a mech: TNJ1 at most 3 between touches) */
static int g_block_id = -1;        /* what refused the last msim_can_step_hr move: the world part (a terrain piece too), -1 none */
static int g_hit_kind;             /* the last refusal: 1 the segment hit (g_hit_t along it), 2 a type 6 sphere (g_push) */
static float g_hit_t, g_push[3], g_hit_at[4];   /* the hit's length along the extended segment; the pushed centre; the object's sphere */
static int32_t g_hit_dos_length, g_hit_dos_dir[3];   /* length and direction of the clipped DOS movement ray */
static float g_hit_ext;            /* the extension of the last tested move (R walking; msim_can_move) */
static int g_impact_part = -1;     /* the object of the last msim_world_impact (its first hit) and its centre */
static float g_impact_at[4];
static const msim_nav *find_nav(const msim *s, const char *name)
{
    int i;
    for (i = 0; i < s->nav_count; i++) if (strcasecmp(s->navs[i].name, name) == 0) return &s->navs[i];
    return NULL;
}

static world_actor *group_leader(msim *s, int table)
{
    /* the first living member leads (the original leader, or its successor once it is destroyed) */
    int i;
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].table == table && s->actors[i].leader && !(s->armed && s->armed[i] && s->units[i].destroyed)) return &s->actors[i];
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].table == table && !(s->armed && s->armed[i] && s->units[i].destroyed)) return &s->actors[i];
    return NULL;
}

/* ---- lancemate orders (engine 0x10014390 / 0x10014290 / 0x10031810) ---- */
const char *const MSIM_STATUS_TEXT[14] = {"None ", "Idle ", "Avoiding ", "Targeting ", "Engaging ", "Disengaging ",
    "In Formation ", "Reconning ", "Defending ", "En Route ", "Disengaging ", "Silent ", "Shutdown ", "Destroyed "};
const char *const MSIM_FORMATION_TEXT[7] = {"Echelon Left", "Echelon Right", "Line Abreast", "Line Astern", "V Form",
    "Wedge", "No Formation"};
/* the acknowledgement table 0x1024ec58: {voice id, text}; the prefix table 0x1024eb40 {voice, "All points" ..} */
static const struct { int voice; const char *text; } ORDER_MSG[11] = {
    {0x00, "cannot do this"}, {0x0a, "attacking your target"}, {0xb4, "joining formation"},
    {0x10a, "patrolling your target"}, {0x71, "running awayyyyyy"}, {0x22, "reports target destroyed"},
    {0x23, "destroyed"}, {0x36, "critical hit"}, {0x0c, "ejecting"}, {0x0d, "reports system shutdown"},
    {0x2a, "reports task complete. Rejoining formation"}};
static const char *const POINT_TEXT[3] = {"All points", "Point 2", "Point 3"};
static const int POINT_VOICE[3] = {2, 264, 265};   /* 0x1024eb40 {voice, text}: ALLPOINT, Point 2, Point 3 */

/* the player's starmates in lance order: point 1 = the first */
static int star_member(const msim *s, int point)
{
    int i, n = 0;
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].friendly && s->actors[i].table == 0 && ++n == point) return i;
    return -1;
}
static int star_point(const msim *s, int actor)
{
    int i, n = 0;
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].friendly && s->actors[i].table == 0) { n++; if (i == actor) return n; }
    return 0;
}
static void msim_order_message(msim *s, int point, int msg)
{
    char line[96];
    if (msg < 0 || msg > 10) return;
    /* 0x10031810(msg, point): the point's entry first (table 0x1024eb40), the message's second (0x1024ec58) - both
     * voices said in turn, the texts joined by a space (0x10031150); no point (-1): the message alone */
    if (point >= 0 && point < 3) snprintf(line, sizeof line, "%s %s", POINT_TEXT[point], ORDER_MSG[msg].text);
    else snprintf(line, sizeof line, "%s", ORDER_MSG[msg].text);
    if (s->on_message) s->on_message(s->message_user, line, point >= 0 && point < 3 ? POINT_VOICE[point] | ORDER_MSG[msg].voice << 16 : ORDER_MSG[msg].voice);
    if (s->log) s->log(s->log_user, line);
}

int msim_point_actor(const msim *s, int point)
{
    int i = star_member(s, point);
    return i >= 0 && !(s->armed[i] && s->units[i].destroyed) ? i : -1;
}

int msim_point_status(const msim *s, int point)
{
    int i = star_member(s, point);
    if (i < 0) return 0;
    if (s->armed[i] && s->units[i].destroyed) return 13;
    return s->minds ? s->minds[i].state + 1 : 0;
}

static void guard_drop(ai_mind *m);
static void guard_enter(const msim *s, ai_mind *m, int code);
static void ai_power_down(msim *s, int i);
static void ai_wake(msim *s, int i);
static void actor_leave_attack(msim *s, int actor);

static int command_target_live(const msim *s, int target)
{
    if (MSIM_IS_THING(target)) {
        float pos[3];
        return msim_thing_point(s, MSIM_THING_OF(target), pos);
    }
    return target >= 0 && target < s->actor_count && s->armed[target] && !s->units[target].destroyed;
}

static int command_target_code(int target)
{
    if (MSIM_IS_THING(target)) return 0x40000 | MSIM_THING_OF(target);
    return target >= 0 ? 0x20000 | (target + 1) : 0;
}

int msim_command(msim *s, int point, int order, int target)
{
    int i, first = point ? point : 1, last = point ? point : 64, msg = -1, given = 0;
    static const int MENU_INDEX[12] = {7, 7, 2, 1, 7, 3, 7, 4, 5, 7, 7, 6};   /* 0x10264468 values per order */
    if (!s->cmd || !s->minds) return 0;
    if (point && msim_point_actor(s, point) < 0) return 0;          /* 0x10014220: no such point */
    switch (order) {
    case MSIM_CMD_ATTACK: msg = 1; break;
    case MSIM_CMD_JOIN: msg = 2; break;
    case MSIM_CMD_DEFEND: msg = 3; break;
    case MSIM_CMD_DISENGAGE: msg = 4; break;
    case MSIM_CMD_SHUTDOWN: msg = 9; break;
    case MSIM_CMD_ENGAGE: break;
    default: return 0;
    }
    if ((order == MSIM_CMD_ATTACK || order == MSIM_CMD_DEFEND) && !command_target_live(s, target)) return 0;
    for (i = first; i <= last; i++) {
        int a = star_member(s, i);
        ai_mind *m;
        if (a < 0) break;
        if (s->armed[a] && s->units[a].destroyed) continue;            /* state 12: cannot */
        m = &s->minds[a];
        if (a == target) continue;
        if (order == MSIM_CMD_ENGAGE) {                                /* toggles engage; the command flags clear */
            s->engage[a] = !s->engage[a];
            s->cmd[a] = 0; s->cmd_target[a] = -1;
            given = 1;
            continue;
        }
        if (s->ai_ok && !ai_allows(&s->ai, m, order)) continue;       /* 0x10013d90: the program lacks the state */
        s->cmd[a] = order;
        s->cmd_target[a] = order == MSIM_CMD_ATTACK || order == MSIM_CMD_DEFEND ? target : -1;
        if (order == MSIM_CMD_JOIN) s->engage[a] = 0;
        actor_leave_attack(s, a);
        if (m->state == AI_FOLLOW || m->state == AI_PATROL) guard_drop(m);   /* exit 0x10013680 (5 / 7) -> 0x10013e90 */
        /* GBL 0x22ef0, the only way into AI state 11: entering it sets object +0x14 |= 0x10 and the controller +0xa4 |= 3
         * (powered down, as a hold node's); any other state entered with that flag clears it and sets +0xa4 = 0, the
         * start-up (0x27b05 case 0: 0x444 + rand(0x16c) ticks, MECTURX2) */
        if (order == MSIM_CMD_SHUTDOWN) ai_power_down(s, a);
        else ai_wake(s, a);
        m->state = order; m->target = order == MSIM_CMD_ATTACK;
        m->tgt = m->target && target >= 0 ? target : -2;
        m->node_tgt = m->target ? command_target_code(target) : 0;
        if (m->target) {
            m->next_fire_tick = target_fire_deadline(s);
        }
        if (s->defend_leg) s->defend_leg[a] = 0;
        if (order == MSIM_CMD_DEFEND) guard_enter(s, m, command_target_code(target));   /* entry case 7 -> 0x10013f00 */
        given = 1;
    }
    s->last_cmd[point < 8 ? point : 7] = MENU_INDEX[order];
    /* Engage at Will sends no message: 0x10014390 leaves the message index at -1 for it (0x10031870's
     * engaged / disengaged lines belong to the systems: MASC, autopilot, chain fire ...) */
    if (order != MSIM_CMD_ENGAGE) msim_order_message(s, point, msg);
    (void)given;
    return 1;
}

int msim_set_formation(msim *s, int formation)
{
    static const char *const FTBL[6] = {"echelonl", "echelonr", "lineabreast", "lineastern", "vform", "wedge"};
    static const char *const SAID[6] = {"echelon left", "echelon right", "line abreast", "line astern", "vee form", "wedge"};
    char line[64];
    int p, a;
    if (formation < 0 || formation > 5 || !s->arch) return -1;
    for (p = 1; (a = star_member(s, p)) >= 0; p++) {
        float x, z;
        if (world3d_formation(s->arch, FTBL[formation], p, &x, &z) == 0) { s->actors[a].form_x = x; s->actors[a].form_z = z; }
    }
    s->star_formation = formation;
    s->last_cmd[0] = 0;
    snprintf(line, sizeof line, "Formation change to %s", SAID[formation]);   /* 0x10031850, table 0x1024ed40 */
    {   /* table 0x1024ed40 {voice, text}: "Formation change to" 11, then the name's own line (79 / 81 / 82 / 83 / 86 / 87),
         * passed as voice | name << 16 (the front end queues the second) */
        static const int NV[6] = {79, 81, 82, 83, 86, 87};
        if (s->on_message) s->on_message(s->message_user, line, 0x0b | NV[formation] << 16);
    }
    if (s->log) s->log(s->log_user, line);
    return 0;
}

/* a node target naming the player: the record that holds the player's GPS (engine: the mission tree's GPS with
 * +0x0e == 0) - USERSTAR in the campaign and Instant Action, the trials' own AMY_STAR / JENNSTAR / CINDUSER ...,
 * training's TNx#USS1 - not the name "UserStar" (the trials' and training's player-target nodes never matched) */
int msim_is_player_rec(const msim *s, const char *t)
{
    if (!t || !t[0]) return 0;
    if (s->player_rec[0]) return strcasecmp(t, s->player_rec) == 0;
    return strcasecmp(t, "UserStar") == 0;
}

/* position of a named target: nav point, a group (by its spawn record), or the player */
static int target_pos(msim *s, const char *name, float *x, float *z, float *radius)
{
    const msim_nav *n = find_nav(s, name);
    int i;
    *radius = 20000.0f;
    /* objects and groups: 200 m (engine 0x10009b80 compares squared distance with 4e8) */
    if (msim_is_player_rec(s, name)) { *x = s->player[0]; *z = s->player[2]; *radius = 20000.0f; return 0; }
    if (n) { *x = n->x; *z = n->z; *radius = n->radius; return 0; }
    for (i = 0; i < s->actor_count; i++)
        if (s->actors[i].leader && strcasecmp(s->actors[i].group, name) == 0) {
            *x = (float)s->actors[i].mech.origin[0]; *z = (float)s->actors[i].mech.origin[2]; *radius = 20000.0f;
            return 0;
        }
    return -1;
}

/* turrets (class 3) and doors (class 7) have their own controller and locomotion (0x10021a50 / 0x100219e0, 0x10021f20 /
 * 0x10021e60): they never walk, turn their body or fall - a turret stays where it was placed, turning only its twist */
static int fixed_unit(const world_actor *ac) { return ac->unit_class == 3 || ac->unit_class == 7; }
static unsigned class_widen(unsigned c) { if (c & 0x730) c |= 0x730; if (c & 3) c |= 3; return c; }   /* 0x1003ddf0 */
static void unit_centre(const msim *s, int u, float c[3]);
/* A node's targets and their test (engine 0x1003ff60 attach, 0x1000a1d0 / 0x10009a50 / 0x10009ab0 / 0x10009b80), see
 * mtbl_world.targets. Attached: units of the record (GPS class +0x18; the player for UserStar, its USERSTAR GPS), nav
 * points of the record (NAVP class +0x1a) and things of the record (GT class +0x12), each when its class widened by
 * 0x1003ddf0 shares a bit with the node kind - at most 40 (0x28). Per target:
 *   destroyed (kinds 1 / 2 / 4): a unit's flags & 0xe, a thing's flags & 0xe, a nav point never
 *   visited (8 / 0x20): a unit inspected by the side, a nav point reached by the player (flag 0x20, set by the reach
 *     test below), a thing inspected
 *   within (0x100 / 0x2000), from the table's unit (table 0: the player; else the group's leader): a nav point within
 *     its radius (3D; radius < 1 -> 200 m), a unit or a thing within 200 m (3D, squared distance <= 4e8, _DAT_1024710c) */
static int tgt_within(msim *s, int table, int type, int idx)
{
    float origin[3], target[3], radius = 20000.0f;
    int leader = -1;
    if (table != 0) {
        const world_actor *l = group_leader(s, table);
        if (!l) return 0;
        leader = (int)(l - s->actors);
    }
    /* GBL 0x16280 compares 3D distances from the leader's object centre. */
    unit_centre(s, leader, origin);
    if (type == 1) {
        const msim_nav *n = &s->navs[idx];
        target[0] = n->x; target[1] = n->y; target[2] = n->z;
        if (n->radius > 0.0f) radius = n->radius;
    } else if (type == 2) {
        unit_centre(s, idx, target);
    } else if (!msim_thing_point(s, idx, target)) {
        const mech3d_part *p = &s->world->parts[s->bld[idx].intact];
        target[0] = (float)p->pos[0]; target[1] = (float)p->pos[1]; target[2] = (float)p->pos[2];
    }
    const double dx = (double)origin[0] - target[0], dy = (double)origin[1] - target[1];
    const double dz = (double)origin[2] - target[2];
    if (dx * dx + dy * dy + dz * dz > (double)radius * radius) return 0;
    /* GBL 0x16280: the player's side has been there (nav flag 0x20, with MECNAVPT 0xe7 the first time - glview) when the
     * table's unit is the player, the player is up (unit +0x15 & 0x20: set at the first power-up, kept while shut down,
     * cleared while starting and when destroyed) and the nav has NAVP +16 set; inside the radius during the start-up
     * marks nothing (the port had marked it at once) */
    if (type == 1 && table == 0 && s->navs[idx].shown && !s->player_unit.destroyed &&
        !((float)s->now < s->player_online_at && !getenv("MW2_NO_STARTUP"))) s->navs[idx].visited = 1;
    return 1;
}
static int tgt_test(msim *s, int table, uint32_t kind, int type, int idx)
{
    if (kind & (MTBL_K_DESTROY1 | MTBL_K_DESTROY2 | MTBL_K_PROTECT)) {
        if (type == 1) return 0;
        if (type == 2) return idx < 0 ? s->player_unit.destroyed : (s->armed[idx] && s->units[idx].destroyed);
        return s->bld[idx].hp <= 0;
    }
    if (kind & (MTBL_K_SCAN | MTBL_K_ALLMAIN)) {
        if (type == 1) return s->navs[idx].visited;
        if (type == 2) return idx >= 0 && s->inspected && s->inspected[idx];
        return s->bld[idx].inspected;
    }
    return tgt_within(s, table, type, idx);
}
static int cb_targets(void *u, int table, int node, uint32_t kind, const char *t, int *n_ok)
{
    /* at most 16 targets a node (GBL 0x4e5a0: count +0xd6 < 0x10; the 3Dfx engine's 40 is not GBL's), in the order the
     * objects are created (ASSUMED here: the player, units, nav points, things - no GBL node has more than 16) */
    msim *s = u;
    int i, n = 0, ok = 0, over = 0;
    (void)node;
    *n_ok = 0;
    if (!t) return 0;
    if (msim_is_player_rec(s, t) && (class_widen(s->player_class) & kind)) { n++; ok += tgt_test(s, table, kind, 2, -1); }
    for (i = 0; i < s->actor_count; i++)
        if (strcasecmp(s->actors[i].group, t) == 0 && (class_widen(s->actors[i].obj_class) & kind)) { if (n < 16) { n++; ok += tgt_test(s, table, kind, 2, i); } else over++; }
    for (i = 0; i < s->nav_count; i++)
        if (strcasecmp(s->navs[i].name, t) == 0 && (class_widen(s->navs[i].cls) & kind)) { if (n < 16) { n++; ok += tgt_test(s, table, kind, 1, i); } else over++; }
    for (i = 0; s->world && i < s->bld_count; i++)
        if (strcasecmp(s->world->parts[s->bld[i].intact].rec, t) == 0 && (class_widen((unsigned)s->bld[i].type) & kind)) { if (n < 16) { n++; ok += tgt_test(s, table, kind, 4, i); } else over++; }
    if (over && getenv("MW2_TARGET_CAP_TRACE")) fprintf(stderr, "%s table %d node %d target %s: %d over the 16\n", s->scene, table, node, t, over);   /* TEST ONLY */
    *n_ok = ok;
    return n;
}

/* the nodes' radio messages (the training instructor, the campaign's star-mates and command): the start message when a
 * node becomes active, the finish message when it succeeds - SNDS records by name, on the voice channel */
/* the node radio lines are its SUCCESS and FAILURE messages (the "S" and "F" names): S when the node succeeds, F
 * when it fails - nothing when a node is merely armed. So the start node's line (yell00bS, the opener) plays as the
 * mission starts, a training step's instruction (trn1_02S) once the previous step completes, a LEAVE warning
 * (genetr2S) when the player strays, and an objective's report when it is actually achieved */
static void cb_started(void *u, int t, int i) { (void)u; (void)t; (void)i; }
static void cb_finished(void *u, int t, int i, int ok)
{
    msim *s = u;
    char line[160];
    const mtbl_node *n = &s->logic.tables[t].nodes[i];
    const char *say = ok ? n->sound_start : n->sound_finish;
    /* GBL 0x164f0: only the player's table (table 0), once per node index (announce flags DAT_000b6fe0), the node's
     * "S" / "F" line with the text "%s successful" / "%s failed" (0xa00d0 / 0xa00e0) of its objective text - none when
     * the node is not shown (+0x5c) or the text starts with a space - its runs of white space made one space (0x15ff0).
     * Nothing is queued once the end sequence has flushed the radio (0x10031640 sets DAT_1024f6c4) */
    if (t == 0 && !s->logic.announced[i] && !s->logic.silent && !(s->end_flush_at && s->now >= s->end_flush_at)) {
        const char *snd = say[0] && strcmp(say, "NULL") != 0 ? say : "";
        char text[96] = "";
        if (s->logic.shown[0][i] && n->text[0] && n->text[0] != ' ') {
            char raw[96];
            int a, b, sp = 0;
            snprintf(raw, sizeof raw, ok ? "%s successful" : "%s failed", n->text);
            for (a = b = 0; raw[a] && b + 1 < (int)sizeof text; a++) {
                int ws = raw[a] == ' ' || (raw[a] >= 9 && raw[a] <= 13);
                if (ws && sp) continue;
                text[b++] = ws ? ' ' : raw[a];
                sp = ws;
            }
            text[b] = 0;
        }
        if (getenv("MW2_RADIO_TRACE")) fprintf(stderr, "radio node %d at %d ms\n", i, (int)s->now);   /* TEST ONLY trace */
        if (s->on_radio_msg) { if (snd[0] || text[0]) s->on_radio_msg(s->shot_user, snd, text); }
        else if (snd[0] && s->on_radio) s->on_radio(s->shot_user, snd);
        s->logic.announced[i] = 1;
    }
    if (!s->log) return;
    snprintf(line, sizeof line, "%6.1fs table %d node %d %s %s%s%s%s", (double)s->now / 1000.0, t, i, mtbl_kind_name(n->kind),
             ok ? "ok" : "FAILED", n->target[0] ? " target " : "", n->target, n->text[0] ? "" : "");
    s->log(s->log_user, line);
    if (n->text[0]) {
        snprintf(line, sizeof line, "        objective \"%s\" %s", n->text, ok ? "complete" : "failed");
        s->log(s->log_user, line);
    }
}

int msim_init(msim *s, prj_archive *a, const char *scene, world_actor *actors, int count)
{
    int player_table;
    bwd_mission m;
    prj_record rec;
    int i, k, *pl_after = NULL;
    const char *pl_rec;
    memset(s, 0, sizeof *s);
    s->fx_follow = -2;
    s->fx_follow_node = -1;
    snprintf(s->scene, sizeof s->scene, "%s", scene);
    s->actors = actors;
    s->actor_count = count;
    s->rng = 12345u;
    {   /* the planet (PLNT chunk) before any unit is built */
        bwd_mission bm;
        combat_planet pl = {1.0f, 0, 100000.0f, 0};
        s->fx_light_ok = 1;
        int r, c;
        if (bwd_mission_load(a, scene, &bm) == 0) {
            for (r = 0; r < bm.record_count; r++)
                for (c = 0; c < bm.records[r].chunk_count; c++) {
                    const bwd_chunk *ch = &bm.records[r].chunks[c];
                    if (strcmp(ch->tag, "PLNT") != 0 || ch->size < 56) continue;
                    pl.gravity_g = (float)(int32_t)(ch->data[0] | (ch->data[1] << 8) | (ch->data[2] << 16) | ((uint32_t)ch->data[3] << 24)) / 65536.0f;
                    pl.temperature = (int32_t)(ch->data[28] | (ch->data[29] << 8) | (ch->data[30] << 16) | ((uint32_t)ch->data[31] << 24));
                    pl.jet_damping = (float)(int32_t)(ch->data[32] | (ch->data[33] << 8) | (ch->data[34] << 16) | ((uint32_t)ch->data[35] << 24));
                    pl.hostile = (ch->data[48] | ch->data[49] | ch->data[50] | ch->data[51]) == 0;
                    s->fx_light_ok = ch->size < 60 || (ch->data[56] | ch->data[57] | ch->data[58] | ch->data[59]) == 0;
                }
            bwd_mission_free(&bm);
        }
        {   /* the mission configuration's overrides (0x1003de10 PLNT handler): DAT_1024ac6c is MW2DIF.CFG read into 0x17
             * zeroed bytes (0x10008ae3 -> 0x100408a0; MW2NET.CFG in a network game): +0xf (16.16) replaces the gravity, +0x13
             * the temperature, when not 0. The shell writes 8 bytes (Combat Variables, FUN_000258e0: fwrite 8 x 1), so a
             * single-player game never has them - only a longer file would */
            unsigned char *dif = NULL;
            size_t dlen = 0;
            dp_add_roots_from_env();
            if (dp_read_file("MW2DIF.CFG", &dif, &dlen) == 0) {
                if (dlen >= 0x17) {
                    int32_t gv = (int32_t)(dif[0xf] | dif[0x10] << 8 | dif[0x11] << 16 | (uint32_t)dif[0x12] << 24);
                    int32_t tv = (int32_t)(dif[0x13] | dif[0x14] << 8 | dif[0x15] << 16 | (uint32_t)dif[0x16] << 24);
                    if (gv) pl.gravity_g = (float)gv / 65536.0f;
                    if (tv) pl.temperature = tv;
                }
                free(dif);
            }
        }
        if (pl.gravity_g <= 0) pl.gravity_g = 1.0f;
        if (getenv("MW2_DEBUG_PLANET")) fprintf(stderr, "planet %s: %.4f g, temp %d, jet damping %.0f\n", scene, pl.gravity_g, (int)pl.temperature, pl.jet_damping);
        combat_set_planet(&pl);
        s->planet = pl;
        /* top speed falls with the planet's gravity: DOSBox, the Timber Wolf at full throttle reads 75 kph on JACK (1.1 g)
         * and 90 on YELL (0.9 g) - YELL timed by its nav range: 34.6 m per 2.135 s = 58.3 km/h; both fit walk MP x
         * 300 cm/s / g (54 / 1.1 = 49, 54 / 0.9 = 60). Engine 0x100190d0: controller +0x88 /= g x 0.0296 x 33.784; DOS
         * in integers (msim_top_speed) */
        for (i = 0; i < count; i++)
            if (actors[i].speed > 0) actors[i].speed = msim_top_speed((int)lrintf(actors[i].speed / 300.0f), pl.gravity_g);
    }
    s->units = calloc((size_t)(count > 0 ? count : 1), sizeof *s->units);
    /* the start-up (engine 0x1001a180 state 0, 0x1001ab71): every mech, the player's too, comes online after
     * startup_ticks: 0x444 + rand(0x16c) ticks = 6.0-8.0 s; until then no throttle, turning, jets or weapons */
    s->online_at = calloc((size_t)(count > 0 ? count : 1), sizeof *s->online_at);
    s->ai_who = malloc((size_t)(count > 0 ? count : 1) * sizeof *s->ai_who);
    for (i = 0; s->ai_who && i < count; i++) s->ai_who[i] = -2;
    s->powered_down = calloc((size_t)(count > 0 ? count : 1), sizeof *s->powered_down);
    s->unit_flank = calloc((size_t)(count > 0 ? count : 1), sizeof *s->unit_flank);
    s->seen_node = malloc((size_t)(count > 0 ? count : 1) * sizeof *s->seen_node);
    for (i = 0; s->seen_node && i < count; i++) s->seen_node[i] = -2;
    for (i = 0; s->online_at && i < count; i++) s->online_at[i] = START_PENDING;
    /* Keep the existing combat stream offset after the startup draws move to the DOS table. */
    for (i = 0; i <= count; i++) (void)rnd_ms(&s->rng);
    s->player_online_at = 1093.0f * 1000.0f / 182.0f;
    combat_damage_live = getenv("MW2_NO_STARTUP") != NULL;   /* DAT_1024c570 = 0 at the mission start (0x1002388d) */
    s->armed = calloc((size_t)(count > 0 ? count : 1), sizeof *s->armed);
    if (!s->units || !s->armed) return -1;
    {   /* the units' heat-sink tiers see the temperature as it stands when each GPS chunk is read: 25 before the tree's
         * PLNT chunk, the planet's after it (GBL 0x4dc98 reads DAT_000a5bf8, set by 0x4f5ba; bwd_after_planet). In most
         * missions every unit comes first: DOSBox CYANSCN1 (-51) and NEWCSCN1 (0), the Timber Wolf with group fire held
         * and the shutdown patched out, heat 43 / 76 / 105-112 / 133 / 155 / 184 at 1-6 s on both, 1.0x falls ~4.6 a
         * second on both - the cold tier would have sunk twice as fast */
        bwd_mission tm;
        int have_tree = bwd_mission_load(a, scene, &tm) == 0;
        pl_after = calloc((size_t)(count > 0 ? count : 1), sizeof *pl_after);
        for (i = 0; pl_after && i < count; i++) {
            pl_after[i] = have_tree && bwd_after_planet(&tm, actors[i].group);
            if (getenv("MW2_DEBUG_PLANET")) fprintf(stderr, "unit %d %s (%s): built %s the planet\n", i, actors[i].loadout, actors[i].group, pl_after[i] ? "after" : "before");
        }
        if (have_tree) bwd_mission_free(&tm);
    }
    for (i = 0; i < count; i++) {
        char up[16];
        size_t q;
        for (q = 0; actors[i].loadout[q] && q < sizeof up - 1; q++) up[q] = (char)toupper((unsigned char)actors[i].loadout[q]);
        up[q] = '\0';
        combat_set_load_temperature(pl_after && pl_after[i] ? s->planet.temperature : COMBAT_TEMP_BEFORE_PLANET);
        s->armed[i] = combat_init(&s->units[i], a, up) == 0;
        s->units[i].roll = dos_roll;
        s->units[i].on_ams_burst = ams_burst;
        s->units[i].on_location_lost = on_location_lost;
        s->units[i].context = s;
        s->units[i].hold_fire_above = 65.0f;     /* AI heat discipline: assumed */
        /* one position for drawing, collision and simulation (engine object +0x50..+0x58): the unit starts at its spawn
         * point's height (NAVP y) - a turret on a cliff top fires from there, a unit above the ground falls to it */
        s->units[i].y = s->units[i].ground = (float)actors[i].mech.origin[1];
        mech3d_hit_weights(&actors[i].mech, s->units[i].hit_w);
    }
    free(pl_after);
    /* the player's mech: the shell writes it to USERSTAR.BWD (first GPS) before launching */
    snprintf(s->player_skel, sizeof s->player_skel, "TIMBRWLF");
    snprintf(s->player_loadout, sizeof s->player_loadout, "TBR00STD");
    s->player_class = 6;   /* the usual GPS class (destroy / protect) when there is no USERSTAR */
    player_table = 0;
    {
        unsigned char *d = NULL;
        size_t len = 0, o = 12;
        static int roots;
        if (!roots) { dp_add_roots_from_env(); roots = 1; }
        int from_tree = 0;
        {   /* the player is the mission tree's GPS with +0x0e == 0 (engine 0x1003f36b sets 0x10259c74 for it, whichever
             * record holds it): the shell's USERSTAR in the campaign / Instant Action (an external part of the tree),
             * the mission's own TNx#USS1 in Cadet Training - the training launch writes no star file (shell
             * FUN_000375a0 skips FUN_0003abb0 -> FUN_0001d540 for screen 14), so a USERSTAR.BWD on disk is stale there */
            bwd_mission pm;
            int r, c, k;
            if (bwd_mission_load(a, scene, &pm) == 0) {
                for (r = 0; r < pm.record_count && !from_tree; r++)
                    for (c = 0; c < pm.records[r].chunk_count && !from_tree; c++) {
                        const bwd_chunk *pc = &pm.records[r].chunks[c];
                        bwd_gps g;
                        if (bwd_gps_decode(pc, &g) != 0 || !g.is_player || !g.skeleton[0] || !g.loadout[0]) continue;
                        if (pc->size >= 26) s->player_class = (unsigned)(pc->data[24] | pc->data[25] << 8);
                        player_table = g.table >= 0 && g.table < 0x10 ? g.table : 0;   /* GPS +4 -> unit +8 (0x1003f34b) */
                        snprintf(s->player_skel, sizeof s->player_skel, "%s", g.skeleton);
                        snprintf(s->player_loadout, sizeof s->player_loadout, "%s", g.loadout);
                        for (k = 0; s->player_skel[k]; k++) s->player_skel[k] = (char)toupper((unsigned char)s->player_skel[k]);
                        for (k = 0; s->player_loadout[k]; k++) s->player_loadout[k] = (char)toupper((unsigned char)s->player_loadout[k]);
                        from_tree = 1;
                        snprintf(s->player_rec, sizeof s->player_rec, "%s", pm.records[r].name);
                    }
                bwd_mission_free(&pm);
            }
        }
        if (!from_tree && dp_read_file("USERSTAR.BWD", &d, &len) == 0) {
            while (o + 8 <= len) {
                uint32_t sz = (uint32_t)(d[o + 4] | (d[o + 5] << 8) | (d[o + 6] << 16) | ((uint32_t)d[o + 7] << 24));
                if (sz < 8 || o + sz > len) break;
                if (memcmp(d + o, "GPS", 3) == 0) {
                    bwd_chunk c;
                    bwd_gps g;
                    memset(&c, 0, sizeof c);
                    memcpy(c.tag, "GPS", 4);
                    c.data = d + o + 8;
                    c.size = sz - 8;
                    if (c.size >= 26) s->player_class = (unsigned)(c.data[24] | c.data[25] << 8);   /* GPS +0x18 (0x1003f38b) */
                    if (bwd_gps_decode(&c, &g) == 0 && g.skeleton[0] && g.loadout[0]) {
                        int k;
                        player_table = g.table >= 0 && g.table < 0x10 ? g.table : 0;   /* GPS +4 -> unit +8 (0x1003f34b) */
                        snprintf(s->player_skel, sizeof s->player_skel, "%s", g.skeleton);
                        snprintf(s->player_loadout, sizeof s->player_loadout, "%s", g.loadout);
                        for (k = 0; s->player_skel[k]; k++) s->player_skel[k] = (char)toupper((unsigned char)s->player_skel[k]);
                        for (k = 0; s->player_loadout[k]; k++) s->player_loadout[k] = (char)toupper((unsigned char)s->player_loadout[k]);
                    }
                    break;
                }
                o += sz;
            }
            free(d);
        }
    }
    if (getenv("MW2_DEBUG_LOADOUT")) fprintf(stderr, "player loadout %s\n", s->player_loadout);   /* tests */
    {   /* the player's GPS: the record holding it (USERSTAR in the campaign / Instant Action), as for the units above */
        bwd_mission tm;
        int after = 0;
        if (bwd_mission_load(a, scene, &tm) == 0) {
            after = bwd_after_planet(&tm, s->player_rec[0] ? s->player_rec : "USERSTAR");
            bwd_mission_free(&tm);
        }
        if (getenv("MW2_DEBUG_PLANET")) fprintf(stderr, "player (%s): built %s the planet\n", s->player_rec[0] ? s->player_rec : "USERSTAR", after ? "after" : "before");
        combat_set_load_temperature(after ? s->planet.temperature : COMBAT_TEMP_BEFORE_PLANET);
    }
    if (combat_init(&s->player_unit, a, s->player_loadout) != 0) {
        if (getenv("MW2_DEBUG_LOADOUT")) fprintf(stderr, "loadout %s failed: TBR00STD\n", s->player_loadout);
        snprintf(s->player_skel, sizeof s->player_skel, "TIMBRWLF");
        snprintf(s->player_loadout, sizeof s->player_loadout, "TBR00STD");
        combat_init(&s->player_unit, a, s->player_loadout);
    }
    s->player_unit.roll = dos_roll;
    s->player_unit.on_ams_burst = ams_burst;
    s->player_unit.on_location_lost = on_location_lost;
    s->player_unit.context = s;
    {   /* Combat Variables: MW2DIF.CFG (the install's, via the datapath roots): +0 unlimited ammo, +1 invulnerability,
         * +3 collision damage, +4 heat tracking, +5 difficulty (defaults: a fresh install's 0 0 1 1 1 1) */
        unsigned char *dif = NULL;
        size_t dlen = 0;
        unsigned char v[8] = {0, 0, 1, 1, 1, 1, 0, 0};
        if (dp_read_file("MW2DIF.CFG", &dif, &dlen) == 0) { memcpy(v, dif, dlen < 8 ? dlen : 8); free(dif); }
        s->player_unit.unlimited_ammo = v[0] != 0;
        s->player_unit.invulnerable = v[1] != 0;
        s->collision_damage = v[3] != 0;
        s->splash = v[2] != 0;   /* SPLASH DAMAGE ("Splash Damage ON / OFF", MW2.EXE 0x46e90 strings), default on */
        for (i = 0; i < count; i++) s->units[i].no_collision_damage = v[3] == 0;   /* a global switch (DAT_1024ac6c + 3): falls too */
        s->player_unit.no_heat = v[4] == 0;
        s->player_unit.no_collision_damage = v[3] == 0;
        combat_set_player_difficulty(&s->player_unit, v[5]);
        s->difficulty = v[5];
        /* the loader's armour factor by difficulty (engine 0x10041410, DOS 0x4c760): the player x 4, the player's side
         * (alliance 0) x 3 / 3 / 4, others x 1 / 3 / 4 - armour and rear armour only */
        combat_set_armor_mult(&s->player_unit, combat_armor_mult(1, 0, v[5]));
        for (i = 0; i < count; i++)
            if (s->armed[i]) combat_set_armor_mult(&s->units[i], combat_armor_mult(0, actors[i].friendly ? 0 : actors[i].alliance, v[5]));
        {   /* MW2SND.CFG +0x24: chunky explosions (default on) */
            unsigned char *snd = NULL;
            size_t sl = 0;
            s->chunky = 1;
            if (dp_read_file("MW2SND.CFG", &snd, &sl) == 0) { if (sl >= 0x28) s->chunky = (snd[0x24] | snd[0x25] << 8 | snd[0x26] << 16 | snd[0x27] << 24) != 0; free(snd); }
        }
        if (getenv("MW2_DEBUG_LOADOUT")) fprintf(stderr, "MW2DIF: unlimited ammo %d, invulnerable %d, collision damage %d, heat tracking %d, difficulty %d\n", v[0], v[1], v[3], v[4], v[5]);
    }
    s->player_unit.hold_fire_above = 65.0f;      /* headless test player; glview sets 0 (you decide) */
    pl_rec = s->player_skel;
    if (mech3d_load(a, s->player_skel, 0, &s->pl_mech) == 0 || (pl_rec = "TIMBRWLF", mech3d_load(a, pl_rec, 0, &s->pl_mech) == 0)) {
        s->pl_mech_ok = 1;
        mech3d_hit_weights(&s->pl_mech, s->player_unit.hit_w);
        /* in the cockpit view the player's object is switched to level of detail 4 (0x100267d0: camera mode 0,
         * 0x1002df50) and the swap (0x10026330 -> 0x10026430) takes the old pieces out of the collision list and
         * puts the new representation's in (0x10029a00, 0x1000db80): the shots meet the cockpit set - head, arms,
         * upper and lower legs (TIMBRWLF: TW5_HEAD 3.5 m wide against TW1_HEAD's 7.3, no hips) */
        s->pl_pit_ok = mech3d_load(a, pl_rec, 4, &s->pl_pit) == 0 && s->pl_pit.part_count > 0;
        if (s->pl_pit_ok) mech3d_use_skeleton(&s->pl_pit, &s->pl_mech);
        s->pl_wreck_ok = mech3d_load(a, pl_rec, 1, &s->pl_wreck) == 0 && s->pl_wreck.part_count > 0;
        if (s->pl_wreck_ok) mech3d_use_skeleton(&s->pl_wreck, &s->pl_mech);
    }
    s->player_cockpit = 1;
    {   /* GBL: the effect pool - the mission's own pool records (fx_load_scene: MW2_SHT1, or the scene's zackSHT1 / petesht1 /
         * tealsht1 / MW2_SHT2 ...), as the engine loads whatever the scene includes (0x50349..: one slot per XPLO object):
         * which types can start at all, their slots, and each slot object's radius (the area damage's reach, 0x52670) */
        s->fxd = calloc(1, sizeof *s->fxd);
        s->fxw = calloc(1, sizeof *s->fxw);
        if (!s->fxd || !s->fxw || fx_load_scene(a, s->fxd, scene) != 0) { free(s->fxd); free(s->fxw); s->fxd = NULL; s->fxw = NULL; }
        s->fx_index = -1;
    }
    {   /* GBL: the projectile pool per weapon kind - MW2_SHT1's BTHG {u16, u16 kind} objects (0x53823 takes a
                             * free slot whose kind is the weapon's +0x10; GBL's file: 11 / 11 / 11 lasers, 32 SRM, 48 LRM, 32
                             * bullets, 8 PPC, 6 gauss, 32 flamer, 8 torpedo, 5 Arrow IV, 3 NARC) */
        prj_record r;
        char pool[8][17];
        int np = fx_pool_records(a, scene, pool, 8), pr, slot = 0;   /* the mission's pool records (the scene's includes: GBL's
                                                            * PETESCN1 petesht1 has no Flamer / Arrow IV / NARC objects) */
        for (pr = 0; pr < np; pr++)
        if (prj_read_named(a, "BWD", pool[pr], &r) == PRJ_OK) {
            int n = bwd_chunks(r.data, r.size, NULL, 0), q, got = 0;
            bwd_chunk *c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
            bwd_obj ob;
            if (c) {
                bwd_chunks(r.data, r.size, c, n);
                for (q = 0; q < n; q++)
                    if (strcmp(c[q].tag, "OBJ") == 0) got = bwd_obj_decode(&c[q], &ob) == 0;
                    else if (strcmp(c[q].tag, "BTHG") == 0 && c[q].size >= 4) {
                        int kd = c[q].data[2] | c[q].data[3] << 8;
                        if (kd >= 0 && kd < 16 && slot < MSIM_MAX_SHOTS && s->gbl_pool[kd] < 64) {
                            const int index = s->gbl_pool[kd]++;
                            s->pool_slot[kd][index] = (uint8_t)slot;
                            /* the object's geometry radius (0x54730 reads *(object +0x6c) +0x40) */
                            if (got) {
                                const float sc[3] = {ob.scale[0] ? (float)ob.scale[0] : 1.0f, ob.scale[1] ? (float)ob.scale[1] : 1.0f, ob.scale[2] ? (float)ob.scale[2] : 1.0f};
                                float rr = fx_model_radius(a, (int)ob.model, sc);
                                s->pool_r[kd][index] = rr > 0 ? rr : 0.0f;
                            }
                        }
                        slot++;
                        got = 0;
                    }
                free(c);
            }
            prj_record_free(&r);
        }
    }
    s->ai_ok = ai_load(&s->ai, a) == 0;
    s->minds = calloc((size_t)(count ? count : 1), sizeof *s->minds);
    s->arch = a;
    s->col_repr = calloc((size_t)(count ? count : 1), 1);
    s->col_lod = calloc((size_t)(count ? count : 1), sizeof *s->col_lod);
    s->col_lod_ok = calloc((size_t)(count ? count : 1), sizeof *s->col_lod_ok);
    s->no_col_lod = getenv("MW2_NO_COL_LOD") != NULL || getenv("MW2_NO_LOD") != NULL;   /* TEST ONLY */
    s->cmd = calloc((size_t)(count ? count : 1), sizeof *s->cmd);
    s->cmd_target = calloc((size_t)(count ? count : 1), sizeof *s->cmd_target);
    s->engage = calloc((size_t)(count ? count : 1), sizeof *s->engage);
    s->player_victim = -1;
    s->mate_target = calloc((size_t)(count ? count : 1), sizeof *s->mate_target);
    s->defend_leg = calloc((size_t)(count ? count : 1), sizeof *s->defend_leg);
    s->provoked = calloc((size_t)(count ? count : 1), sizeof *s->provoked);
    s->anim_pl = calloc((size_t)(count ? count : 1), sizeof *s->anim_pl);
    for (i = 0; s->anim_pl && i < count; i++) anim_player_init(&s->anim_pl[i], actors[i].mech.anim_rate > 0 ? actors[i].mech.anim_rate : 70);
    s->bump_with = calloc((size_t)(count ? count : 1), sizeof *s->bump_with);
    s->aim = calloc((size_t)(count ? count : 1), sizeof *s->aim);
    memset(&s->player_aim, 0, sizeof s->player_aim);
    s->reticle_actor = s->reticle_bld = -1;
    s->contact_frac = calloc((size_t)(count ? count : 1), sizeof *s->contact_frac);
    s->contact_acc = calloc((size_t)(count ? count : 1), sizeof *s->contact_acc);
    s->across = calloc((size_t)(count ? count : 1), sizeof *s->across);
    s->contact_hold = calloc((size_t)(count ? count : 1), sizeof *s->contact_hold);
    s->player_sel_w = 0;
    s->player_lock_target = -1;
    s->inspected = calloc((size_t)(count ? count : 1), 1);
    s->player_nav = -1;
    s->star_formation = -1;
    for (i = 0; i < 8; i++) s->last_cmd[i] = 7;                       /* "No Cmd" */
    for (i = 0; i < count && s->engage && s->cmd_target; i++) {
        s->cmd_target[i] = -1;
        if (s->mate_target) s->mate_target[i] = -1;
        s->engage[i] = !(actors[i].friendly && actors[i].table == 0);   /* 0x100124a0: the player's group 0 */
    }
    for (i = 0; s->minds && i < count; i++) ai_init(&s->minds[i], actors[i].leader ? AIP_LDEFEND : AIP_FDEFEND);
    for (i = 0; s->minds && i < count; i++) {   /* GBL 0x217b0: GPS skill 100-103, the boss profiles */
        int sk, lv, gf;
        if (ai_gbl_profile(&s->minds[i], actors[i].ai_skill, &sk, &lv, &gf)) {
            actors[i].ai_skill = sk;
            actors[i].ai_level = lv;
            if (s->units) s->units[i].group_fire = gf;
        }
        ai_set_class(&s->minds[i], actors[i].unit_class, s->units ? s->units[i].tons : 0);
    }
    if (getenv("MW2_AI_SEED")) for (i = 0; s->minds && i < count; i++) s->minds[i].rng ^= (unsigned)strtoul(getenv("MW2_AI_SEED"), NULL, 0) * 2654435761u;   /* TEST ONLY: sample the AI's random choices */
    s->air_speed = calloc((size_t)(count ? count : 1), sizeof *s->air_speed);
    s->avoid_next = calloc((size_t)(count ? count : 1), sizeof *s->avoid_next);
    s->avoid_side = calloc((size_t)(count ? count : 1), sizeof *s->avoid_side);
    s->avoid_len = calloc((size_t)(count ? count : 1), sizeof *s->avoid_len);
    s->height = calloc((size_t)(count ? count : 1), sizeof *s->height);
    s->wreck_until = calloc((size_t)count + 1, sizeof *s->wreck_until);
    s->msg_seen = calloc((size_t)(count ? count : 1), sizeof *s->msg_seen);
    s->twist_limit = calloc((size_t)(count ? count : 1), sizeof *s->twist_limit);
    s->radius = calloc((size_t)(count > 0 ? count : 1), sizeof *s->radius);
    s->fly_seen = calloc((size_t)count + 1, sizeof *s->fly_seen);
    s->scattered = calloc((size_t)count + 1, sizeof *s->scattered);
    s->centre_h = calloc((size_t)(count > 0 ? count : 1), sizeof *s->centre_h);
    s->draw_lift = calloc((size_t)(count > 0 ? count : 1), sizeof *s->draw_lift);
    for (i = 0; s->twist_limit && s->radius && s->centre_h && i < count; i++) {
        prj_record mg;
        s->twist_limit[i] = 90.0f;
        s->radius[i] = 450.0f;
        s->centre_h[i] = 550.0f;
        if (prj_read_named(a, "MGEO", actors[i].skel, &mg) == PRJ_OK) {
            if (mg.size >= 24)
                s->twist_limit[i] = (float)(int32_t)(mg.data[20] | (mg.data[21] << 8) | (mg.data[22] << 16) | ((uint32_t)mg.data[23] << 24)) / 65536.0f;
            if (mg.size >= 28) {   /* int[6]: Timber Wolf 545, Kit Fox 450, Mad Dog 500, Nova 600, Elemental 170 */
                int32_t r = (int32_t)(mg.data[24] | (mg.data[25] << 8) | (mg.data[26] << 16) | ((uint32_t)mg.data[27] << 24));
                int32_t hc = (int32_t)(mg.data[0] | (mg.data[1] << 8) | (mg.data[2] << 16) | ((uint32_t)mg.data[3] << 24));
                /* SUBD's DOS contact radius is 150 m (controller +0xec). */
                if (r > 0 && (r < 5000 || actors[i].unit_class == 2)) s->radius[i] = (float)r;
                int air = actors[i].unit_class == 5 || actors[i].unit_class == 8;
                /* aircraft and dropships: int[0] is their flying height (AIRCRFT* 30-100 m, DROPA 75 m) */
                if (hc > 0 && (hc < 5000 || (air && hc <= 20000))) s->centre_h[i] = (float)hc;
                if (air && s->draw_lift) s->draw_lift[i] = s->centre_h[i];
            }
            prj_record_free(&mg);
        }
        /* The turret controller copies the root's position straight into
         * the unit's centre (GBL 0x2efde). Its model has no walking offset. */
        if (actors[i].unit_class == 3) s->centre_h[i] = 0.0f;
    }
    /* GBL class 2 (the skeleton's GP class: AIRCRF1D / AIRCRFTD fighters and helicopters, SUBA / SUBB / SUBD submarines,
     * VEHICLEB / VEHICLEH hovercraft): the movement (0x26d05) ends every step with the object's y = controller +0xd0
     * (0x278ac: `cmp $2,(class)` -> y = +0xd0) - the MGEO int[0] the MGDF chunk loads (0x500a6 -> 0x4ca90), absolute.
     * New in GBL (the base DOS 0x26995 and the 3D editions have no such test). The unit flies level at that height: it
     * never falls or climbs, and is "on the ground" there (its ground test's gap is never above +0xd0). ZACK's fighters
     * 3950 m (the JumpShip's deck ~3904 m), BRON / TIM helicopters 95 m, PETE's submarines 185-250 m */
    s->fly_y = calloc((size_t)(count > 0 ? count : 1), sizeof *s->fly_y);
    for (i = 0; s->fly_y && i < count; i++) {
        prj_record sr, mg;
        s->fly_y[i] = NAN;
        if (actors[i].unit_class != 2 || prj_read_named(a, "BWD", actors[i].skel, &sr) != PRJ_OK) continue;
        {
            int nc = bwd_chunks(sr.data, sr.size, NULL, 0), q;
            bwd_chunk *cc = nc > 0 ? calloc((size_t)nc, sizeof *cc) : NULL;
            char mgname[17] = "";
            if (cc) {
                bwd_chunks(sr.data, sr.size, cc, nc);
                for (q = 0; q < nc; q++)
                    if (strcmp(cc[q].tag, "MGDF") == 0 && cc[q].size > 2) {   /* {i16 id, name}: the MGEO record */
                        size_t l = cc[q].size - 2 < 16 ? cc[q].size - 2 : 16;
                        memcpy(mgname, cc[q].data + 2, l); mgname[l] = '\0';
                    }
                free(cc);
            }
            if (!mgname[0]) snprintf(mgname, sizeof mgname, "%s", actors[i].skel);
            if (prj_read_named(a, "MGEO", mgname, &mg) == PRJ_OK) {
                if (mg.size >= 4) s->fly_y[i] = (float)(int32_t)(mg.data[0] | (mg.data[1] << 8) | (mg.data[2] << 16) | ((uint32_t)mg.data[3] << 24));
                prj_record_free(&mg);
            }
        }
        prj_record_free(&sr);
        if (!isnan(s->fly_y[i])) {   /* the first move frame puts it there (the GPS start's height before) */
            s->units[i].y = s->units[i].ground = s->fly_y[i];
            actors[i].mech.origin[1] = (int32_t)lrintf(s->fly_y[i]);
            /* The controller reads its initial yaw back from the placed matrix. */
            const int32_t yaw = (int32_t)lrintf(actors[i].mech.heading * 65536.0f);
            actors[i].mech.heading = (float)dos_atan2(dos_sin(yaw), dos_cos(yaw)) / 65536.0f;
        }
    }
    {
        prj_record mg;
        s->player_radius = 545.0f; s->player_centre_h = 550.0f;
        if (prj_read_named(a, "MGEO", s->player_skel, &mg) == PRJ_OK) {
            if (mg.size >= 28) {
                int32_t r = (int32_t)(mg.data[24] | (mg.data[25] << 8) | (mg.data[26] << 16) | ((uint32_t)mg.data[27] << 24));
                int32_t hc = (int32_t)(mg.data[0] | (mg.data[1] << 8) | (mg.data[2] << 16) | ((uint32_t)mg.data[3] << 24));
                if (r > 0 && r < 5000) s->player_radius = (float)r;
                if (hc > 0 && hc < 5000) s->player_centre_h = (float)hc;
            }
            prj_record_free(&mg);
        }
    }
    for (i = 0; s->height && i < count; i++) {
        int p2, v;
        float top = 0;
        for (p2 = 0; p2 < actors[i].mech.part_count; p2++) {
            const mech3d_part *pp = &actors[i].mech.parts[p2];
            if (pp->model.object_count < 1) continue;
            for (v = 0; v < pp->model.objects[0].vert_count; v++) {
                float y = (float)(pp->model.objects[0].verts[v].y + pp->pos[1] - actors[i].mech.origin[1]);
                if (y > top) top = y;
            }
        }
        s->height[i] = top > 100 ? top : 600;
    }
    for (i = 0; s->draw_lift && i < count; i++)   /* hung from the centre from the start (msim_draw_y) */
        if (s->draw_lift[i] != 0.0f) {
            actors[i].mech.origin[1] = (int32_t)(s->units[i].y + s->draw_lift[i]);
            mech3d_pose(&actors[i].mech, NULL, 0);
        }
    if (prj_read_named(a, "BWD", scene, &rec) != PRJ_OK) return -1;
    mtbl_logic_init(&s->logic, rec.data, rec.size);
    prj_record_free(&rec);
    /* nav points: every NAVP in the mission tree, keyed by its record name */
    if (bwd_mission_load(a, scene, &m) == 0) {
        s->music_track = m.music_track;
        s->clim_m = m.clim_m;
        for (i = 0; i < m.record_count && s->nav_count < MSIM_MAX_NAVS; i++)
            for (k = 0; k < m.records[i].chunk_count; k++) {
                bwd_navpoint nv;
                if (bwd_navp(&m.records[i].chunks[k], &nv) != 0) continue;
                snprintf(s->navs[s->nav_count].name, sizeof s->navs[0].name, "%s", m.records[i].name);
                snprintf(s->navs[s->nav_count].label, sizeof s->navs[0].label, "%.21s", nv.name);
                /* engine 0x1001cea0: skipped when NAVP +16 is 0 or +22 differs from the unit's +8 - the player's table,
                 * its GPS +4 (the loader 0x1003f34b: the byte, 0 when 0x10 or more; 0 in all 50 mission trees' player GPS
                 * and in the shell's USERSTAR). The runtime flags (+0x24 of the nav record, NAVP +18 at load: 0 in all 629
                 * NAVPs) gain only 1 (the AI's own temporary points, 0x1001cab0 - never in the player's list) and 0x20
                 * (visited); 0x40 (0x1001cea0 with 0x10000, 0x10015c00's 0x1000ad40 call) and 0x100 (0x10020e40) are
                 * never set */
                s->navs[s->nav_count].selectable = nv.shown != 0 && nv.team == player_table;
                s->navs[s->nav_count].shown = nv.shown != 0;
                s->navs[s->nav_count].x = (float)nv.x;
                s->navs[s->nav_count].y = (float)nv.y;
                s->navs[s->nav_count].z = (float)nv.z;
                /* NAVP radius x100 (assumed metres -> cm); engine default 20,000 when unset */
                s->navs[s->nav_count].radius = nv.radius > 0 ? (float)nv.radius * 100.0f : 20000.0f;
                {   /* NAVP +0x1a: the class the objective nodes attach it by (0x1003ef3a) */
                    const bwd_chunk *nc = &m.records[i].chunks[k];
                    s->navs[s->nav_count].cls = nc->size >= 28 ? (unsigned)(nc->data[26] | nc->data[27] << 8) : 0x100u;
                }
                s->nav_count++;
                break;
            }
        bwd_mission_free(&m);
    }
    /* the player starts at table 0's start node target (e.g. CYANST01) */
    if (s->logic.table_count > 0) {
        const msim_nav *st = find_nav(s, s->logic.tables[0].nodes[0].target);
        if (st) { s->player[0] = st->x; s->player[2] = st->z; s->player_unit.y = st->y; if (getenv("MW2_DBG_START")) fprintf(stderr, "START %s y=%.0f ground=%.0f\n", st->name, (double)st->y, (double)msim_ground(s, st->x, st->z, 1e9f)); }
    }
    s->player_target = -1;
    s->player_facing = 0;
    {   /* the start point's facing */
        bwd_mission bm;
        int r, c;
        if (s->logic.table_count > 0 && bwd_mission_load(a, scene, &bm) == 0) {
            for (r = 0; r < bm.record_count; r++)
                if (strcasecmp(bm.records[r].name, s->logic.tables[0].nodes[0].target) == 0)
                    for (c = 0; c < bm.records[r].chunk_count; c++) {
                        bwd_navpoint nv;
                        if (bwd_navp(&bm.records[r].chunks[c], &nv) == 0) { s->player_heading = s->player_facing = nv.heading; break; }
                    }
            bwd_mission_free(&bm);
        }
    }
    return 0;
}


/* Each AI unit's enemy: friendlies (the player's lance) fight the nearest live hostile mech; hostiles
 * fight the nearest of the player and the friendlies. Returns 0 if there is none.
 * *who = actor index, or -1 for the player. */
/* power down (0x10014520 states 10 / 11: object +0x14 |= 0x10, mech +0xa0 |= 3) and wake (0x10013790: a new state entry
 * clears it and the start-up runs again - 0x444 + rand(0x16c) ticks; NONPSTRT 0x104 at the mech once the player is up) */
static unsigned rnd_ms(unsigned *x);
static void ai_power_down(msim *s, int i)
{
    if (s->powered_down) s->powered_down[i] = 1;
    if (s->online_at && s->actors[i].unit_class == 3) s->online_at[i] = TURRET_SHUTDOWN;
}

static void actor_leave_attack(msim *s, int actor)
{
    ai_mind *mind = &s->minds[actor];
    if (mind->state != AI_ATTACK) return;
    const int target = mind->tgt >= -1 || !s->ai_who ? mind->tgt : s->ai_who[actor];
    int *slots = NULL;
    if (target == -1) slots = s->flank_slots;
    else if (target >= 0 && target < s->actor_count && s->unit_flank) slots = s->unit_flank[target];
    ai_leave_attack(mind, slots);
    s->units[actor].ai_trigger = 0;
}

static int unit_starting(const msim *s, int i, int32_t now)
{
    return s->online_at && (s->online_at[i] < 0.0f || (float)now < s->online_at[i]);
}
/* the unit's controller is up (GBL 0x27b05 state +0xa4 == 2): not starting up (states 0 / 1, online_at), not shut down
 * (state 3: heat, 0x252b0) and not powered down (AI states 10 / 11, 0x22ef0: +0xa4 |= 3) */
static int unit_up(const msim *s, int i, const ai_mind *m)
{
    if (unit_starting(s, i, s->now)) return 0;
    if (s->units[i].shutdown || (s->powered_down && s->powered_down[i])) return 0;
    return !(m && (m->state == AI_REST || m->state == AI_SHUTDOWN));
}
/* a unit's state 0 -> 1 (0x1001ab71): an enemy (0x10019040 == 1) NONPSTRT 0x104 only once the player is up (+0x15 &
 * 0x20), any other MECTURX2 0xf7 - both at the mech */
static void unit_startup_sound(msim *s, int i)
{
    float p3[3] = {(float)s->actors[i].mech.origin[0], msim_unit_centre_y(s, i), (float)s->actors[i].mech.origin[2]};
    int enemy = (s->actors[i].friendly ? 0 : s->actors[i].alliance) == 1;
    /* only the units the mech controller runs: GBL's class table 0xa6520 (8 ints a class) gives classes 1, 2, 4, 5, 6 and
     * 8 the mech controller 0x28a00 / 0x26a50 / 0x26d00 / 0x27b00 (whose state 0 -> 1 plays these and posts message 0x1a,
     * 0x28567..0x2857d), class 3 (turrets) the artillery controller 0x2f300 / 0x2eed0 / 0x2f050 / 0x2f0f0 and class 7
     * 0x33c90 / 0x337a0 / 0x33950 / 0x33a20 - neither plays 0x104 / 0xf7 nor calls 0x42e40, so a turret or door powering
     * up is silent and posts no "Enemy power-up detected" */
    if (!s->on_sound || s->actors[i].unit_class == 3 || s->actors[i].unit_class == 7) return;
    if (!enemy) s->on_sound(s->shot_user, 0xf7, p3);
    else if (s->now >= s->player_online_at && !s->player_unit.destroyed) {   /* +0x15 & 0x20: set at state 2, kept through a shutdown (state 3), cleared in states 0 / 4 */
        s->on_sound(s->shot_user, 0x104, p3);
        /* GBL 0x27b05 case 0 (0x2851a..): with the sound, message 0x1a "Enemy power-up detected" (0x42e40(0x1a)) - at
         * the restart's beginning, not when the start-up ends (the 3Dfx edition's 0x1001a180 state 2). DOSBox ANDYSCN1
         * (table 5 "Sleeping", a hold of 20 s): the text up at ~25 s, the port's at 27.7 s after the 6-8 s start-up */
        if (s->on_message) s->on_message(s->message_user, "Enemy power-up detected", 74);
    }
}
/* Turrets in controller state 3 take an extra pass to reach startup. */
static int unit_boot_rolls(const msim *s, int i)
{
    return s->boot_frame == 2 || (s->boot_frame == 3 && s->actors[i].unit_class == 3);
}

static void ai_wake(msim *s, int i)
{
    if (!s->powered_down || !s->powered_down[i]) return;
    s->powered_down[i] = 0;
    if (s->online_at) s->online_at[i] = START_PENDING;
}

static int startup_sound_in_range(const msim *s, int i)
{
    int32_t geometry[4];
    msim_target_geometry((int32_t)lrintf(s->actors[i].mech.origin[0] - s->player[0]),
                    (int32_t)lrintf(msim_unit_centre_y(s, i) - msim_unit_centre_y(s, -1)),
                    (int32_t)lrintf(s->actors[i].mech.origin[2] - s->player[2]), geometry);
    return (!s->clim_m || geometry[3] / 100 < s->clim_m) && sfx_pos_level(geometry[3]) > 0;
}

static void unit_first_start(msim *s, int i)
{
    if (!s->online_at || s->online_at[i] >= 0.0f || s->boot_frame < 2) return;
    if (s->online_at[i] == TURRET_SHUTDOWN) {
        /* GBL 0x2f2a2: the turret restarts on its next controller pass,
         * while the AI and target selection still honour its hold order. */
        s->online_at[i] = START_PENDING;
        return;
    }
    if (s->actors[i].unit_class != 3 && s->powered_down && s->powered_down[i]) return;
    const int boot = unit_boot_rolls(s, i);
    const unsigned ticks = startup_ticks(s);
    s->online_at[i] = startup_ready_at(s->now, ticks);
    if (boot && !fixed_unit(&s->actors[i]) &&
        (s->actors[i].friendly || s->actors[i].alliance != 1) && startup_sound_in_range(s, i))
        (void)dos_roll(s, 10);   /* GBL 0x4184d selects the startup sound fallback. */
    if (getenv("MW2_STARTUP_TRACE"))
        fprintf(stderr, "startup timer slot %d at tick %d delay %u online %.3fs\n",
                i + 1, (int)((int64_t)s->now * 182 / 1000), ticks, s->online_at[i] / 1000.0);
    unit_startup_sound(s, i);
}

static int32_t target_fire_deadline(msim *s)
{
    const unsigned roll = dos_roll(s, 10);
    return sim_ticks(s) + (int32_t)(roll * 18u);
}
/* TEST ONLY (glview MW2_TEST_APOWER): power actor i down (up = 0) or wake it (up = 1) as a mission node would */
void msim_test_power(msim *s, int i, int up)
{
    if (i < 0 || i >= s->actor_count) return;
    if (up) ai_wake(s, i); else ai_power_down(s, i);
}
static int task_pos(const msim *s, int code, float p[3], float *range);
/* BRANSCN1's DUMBTURT units (BRANUST1-4, the player's side; every node the DUMMY model, mech3d.c: no parts): DOSBox with the
 * scene's positions moved (MW2.PRJ NAVPs patched) - BRANUST3 put 12 m from BRANENT4 still leaves that turret firing on the
 * player 54 m off (it is never picked, and nothing it does turns the turret on it); with the four moved away the hits from
 * ahead stop (BRANENT3, 347 m ahead, never wakes: a DUMBTURT 201 m from it was the enemy within its GPS range a); with the
 * enemy turrets moved away nothing hits the player. DUMBTURT can fire on mission targets (ZACKSCN1 slots 6–9 at 0x53865).
 * It has no reticle geometry, but the scripted AI's condition 7 can select it (BRANSCN1 slots 10 and 11 at 0x22740). */
static int dummy_unit(const msim *s, int k) { return k >= 0 && k < s->actor_count && s->actors[k].mech.part_count == 0; }
/* GBL 0x2aee0 derives the ranges from the same quantized angles used to aim. */
void msim_target_geometry(int32_t x, int32_t y, int32_t z, int32_t out[4])
{
    const int32_t bearing = dos_atan2(x, z);
    const int use_x = llabs((long long)x) > llabs((long long)z);
    const int32_t base = use_x ? dos_sin(bearing) : dos_cos(bearing);
    const int64_t scale = INT64_C(1) << 29;
    const int32_t level = base ? (int32_t)((use_x ? x : z) * scale / base) : 0;
    const int32_t pitch = dos_atan2(y, level);
    const int32_t cosine = dos_cos(pitch);
    out[0] = bearing;
    out[1] = pitch;
    out[2] = level;
    out[3] = cosine ? (int32_t)(level * scale / cosine) : 0;
}

static void enemy_geometry(ai_view *view, float dy)
{
    int32_t geometry[4];
    msim_target_geometry((int32_t)lrintf(view->enemy_x - view->self_x), (int32_t)lrintf(dy),
                    (int32_t)lrintf(view->enemy_z - view->self_z), geometry);
    view->enemy_bearing = (float)geometry[0] / 65536.0f;
    view->enemy_elev = (float)geometry[1] / 65536.0f;
    view->enemy_dist = (float)geometry[2];
    view->enemy_dist3 = (float)geometry[3];
}

static int pick_enemy(const msim *s, int i, float *ex, float *ez, float *ey, float *eface, float *eh, int *who)
{
    const world_actor *ac = &s->actors[i];
    float best = 1e30f, x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2];
    int k, found = 0;
    /* the enemy iterator (0x10013a50): units of another alliance, never neutrals (2); a neutral itself picks nobody -
     * DOSBox (TNW1: the instructor, alliance 2, never fires at the player unprovoked over 40 s; session 11's trace) -
     * until the player hits it (0x10014110 -> 0x10013370, s->player_victim). A unit turned on its attacker
     * (0x10012520) takes that one. */
    int self_al = ac->friendly ? 0 : ac->alliance, f = s->minds ? s->minds[i].tgt : -2;
    /* Both the AI view and the weapons controller use the assigned target. */
    const int ordered = ac->friendly && ac->table == 0 && !s->player_unit.destroyed &&
                        s->cmd && s->cmd_target && s->cmd[i] == MSIM_CMD_ATTACK;
    if (ordered) {
        f = s->cmd_target[i];
        if (MSIM_IS_THING(f)) {
            float pos[3];
            if (!msim_thing_point(s, MSIM_THING_OF(f), pos)) return 0;
            *ex = pos[0]; *ez = pos[2]; *ey = pos[1]; *eface = 0; *eh = 0; *who = -3;
            return 1;
        }
        if (f < 0) return 0;
    }
    if (f == -1 && !s->player_unit.destroyed) {
        *ex = s->player[0]; *ez = s->player[2]; *ey = s->player_unit.y; *eface = s->player_facing; *eh = 0; *who = -1;
        return 1;
    }
    if (f >= 0 && f < s->actor_count && s->armed[f] && !s->units[f].destroyed) {
        *ex = (float)s->actors[f].mech.origin[0]; *ez = (float)s->actors[f].mech.origin[2];
        *ey = s->units[f].y; *eface = s->actors[f].mech.heading; *eh = s->height ? s->height[f] : 0; *who = f;
        return 1;
    }
    if (ordered || f >= -1) return 0;   /* a lost target reaches the AI's next rule */
    if (s->minds && s->minds[i].tgt == -2 && (s->minds[i].state == AI_TARGET || s->minds[i].state == AI_ATTACK) &&
        ((s->minds[i].node_tgt >> 16) == 1 || (s->minds[i].node_tgt >> 16) == 4)) {
        /* a node task's nav point or thing as the target +0x14e (0x10014ba0 kinds 1 / 2 / 8): aimed at and fired on like a
         * unit (0x100231a0, 0x100232b0's window by its distance); destroyed -> none (condition 6 / 0x10013c40 flag 4).
         * who = -3: not a unit */
        float p[3], r;
        if (!task_pos(s, s->minds[i].node_tgt, p, &r)) return 0;
        *ex = p[0]; *ez = p[2]; *ey = p[1]; *eface = 0; *eh = 0; *who = -3;
        return 1;
    }
    if (self_al != 0 && !s->player_unit.destroyed && (self_al != 2 || s->player_victim == i || (s->provoked && s->provoked[i] > 0))) {
        float dx = s->player[0] - x0, dz = s->player[2] - z0;
        best = dx * dx + dz * dz;
        *ex = s->player[0]; *ez = s->player[2]; *ey = s->player_unit.y; *eface = s->player_facing; *eh = 0; *who = -1;
        found = 1;
    }
    for (k = 0; k < s->actor_count; k++) {
        float dx, dz, d;
        int al = s->actors[k].friendly ? 0 : s->actors[k].alliance;
        if (k == i || !s->armed[k] || s->units[k].destroyed || al == self_al || al == 2 || self_al == 2 || dummy_unit(s, k)) continue;
        dx = (float)s->actors[k].mech.origin[0] - x0; dz = (float)s->actors[k].mech.origin[2] - z0;
        d = dx * dx + dz * dz;
        if (d < best) {
            best = d; found = 1; *who = k;
            *ex = (float)s->actors[k].mech.origin[0]; *ez = (float)s->actors[k].mech.origin[2];
            *ey = s->units[k].y; *eface = s->actors[k].mech.heading; *eh = s->height ? s->height[k] : 0;
        }
    }
    return found;
}

/* GBL 0x224c0 keeps each enemy nearer than all before it. A groupmate's
 * target can shorten that distance without replacing the pick. The range
 * check at 0x2268b uses the selected target's distance. */
static int c7_pick(const msim *s, int i, float *nearest)
{
    const world_actor *ac = &s->actors[i];
    float best = 1e30f, x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2];
    int self_al = ac->friendly ? 0 : ac->alliance, pick = -2, k, q;
    int cur = ac->table < s->logic.table_count ? s->logic.current[ac->table] : -1;
    int kind4 = cur >= 0 && s->logic.tables[ac->table].nodes[cur].kind == 4;
    *nearest = 1e30f;
    for (k = -1; k < s->actor_count; k++) {
        float dx, dz, d;
        int claimed = 0;
        if (k < 0) {
            if (self_al == 0 || s->player_unit.destroyed || (self_al == 2 && s->player_victim != i && !(s->provoked && s->provoked[i] > 0))) continue;
            dx = s->player[0] - x0; dz = s->player[2] - z0;
        } else {
            int al = s->actors[k].friendly ? 0 : s->actors[k].alliance;
            if (k == i || !s->armed[k] || s->units[k].destroyed || al == self_al || al == 2 || self_al == 2) continue;
            dx = (float)s->actors[k].mech.origin[0] - x0; dz = (float)s->actors[k].mech.origin[2] - z0;
        }
        int32_t geometry[4];
        msim_target_geometry((int32_t)lrintf(dx), 0, (int32_t)lrintf(dz), geometry);
        d = (float)geometry[2];
        if (d >= best) continue;
        best = d;
        for (q = 0; q < s->actor_count && !kind4 && s->minds; q++) {
            const ai_mind *mq = &s->minds[q];
            if (q == i || s->actors[q].table != ac->table || !s->armed[q] || s->units[q].destroyed ||
                (s->powered_down && s->powered_down[q])) continue;
            if (mq->state != AI_TARGET && mq->state != AI_ATTACK) continue;
            if (mq->tgt == k) { claimed = 1; break; }
        }
        if (!claimed) {
            pick = k;
            *nearest = d;
        }
    }
    return pick;
}

/* group target sharing (0x10011c50 -> 0x10014ba0 -> 0x10014920): a sighting posted to the group's leader (condition 7
 * with its target, +0x144 / +0x146) sends ONE member at the target per event - not the leader, not commanded
 * (+0x152 & 3), not in state 2 / 3, with weapons left (0x10020880) and the engage flag +0x154 set; the leader only if no
 * member qualifies. The member is the one whose loadout rating +0x150 (combat_mek_rating, 0x10041c80) is closest to
 * the target's (|difference| as ints of the two u16s; the first in lance order on a tie; a difference of 0x7fff or more
 * never wins). leader: actor index, -1 = the player leads (the player's star). */
static int assign_ok(const msim *s, int q)
{
    const ai_mind *m = &s->minds[q];
    if (!s->armed[q] || s->units[q].destroyed || (s->cmd && s->cmd[q]) || m->fled || m->lock_bits) return 0;
    if (m->state == AI_TARGET || m->state == AI_ATTACK || (s->engage && !s->engage[q])) return 0;
    if (combat_max_range(&s->units[q]) <= 0) return 0;
    return ai_allows(&s->ai, m, AI_TARGET);   /* 0x10013e00 -> 0x10013d90 */
}
static void ai_wake(msim *s, int i);
static void group_assign(msim *s, int table, int leader, int who)
{
    int q, pick = -1, best = 0x7fff;
    int want = who == -1 ? s->player_unit.rating : who >= 0 && who < s->actor_count ? s->units[who].rating : 0;
    for (q = 0; q < s->actor_count; q++) {
        int d;
        if (s->actors[q].table != table || q == leader || (leader < 0 && !s->actors[q].friendly)) continue;
        if (!assign_ok(s, q)) continue;
        d = abs((int)s->units[q].rating - want);
        if (d < best) { best = d; pick = q; }
    }
    if (pick < 0 && leader >= 0 && assign_ok(s, leader)) pick = leader;
    if (pick < 0) return;
    {
        ai_mind *m = &s->minds[pick];
        actor_leave_attack(s, pick);
        ai_save_assignment(m);
        m->state = AI_TARGET; m->target = 1; m->tgt = who; m->node_tgt = 0;
        m->next_fire_tick = target_fire_deadline(s);   /* entry case 2 (GBL 0x22ef0: rand(10) x 0x12) */
        ai_wake(s, pick);
    }
}

/* the node's targets (0x10014ba0), each tick the group's leader runs it for its star - never the player's star: the node
 * kind (+0x3c) must be non-zero and not 0x10 / 0x200 / 0x400 / 0x800 (mask 0xe10). The node's attached targets
 * (+0x128 count, +0x129 ids; cb_targets' order and class test) are taken in order; a target is skipped once done
 * (0x10013c40: kinds 1 / 2 / 4 / 0x1000 destroyed, 8 / 0x100 inspected / visited) or once covered: the node's count
 * (+0xb3; 0 = every member, leader included, not powered down) of members already on it (+0x14e) in the kind's state
 * (1 / 2: 2 or 3; 4: 7; 8: 2; 0x20 / 0x100 / 0x400: 8; 0x1000: any; 0x2000: 4). The first target left gets ONE member:
 * the first in lance order, not the leader, idle (0) or following (5) with weapons left (0x10020880); else the leader if
 * it idles with weapons; it enters the kind's state on the target (0x10013d40 -> 0x10013e00; while it has a state pushed
 * (+0x140), that pushed state is replaced instead) and takes the node's lock bits (0x100146e0) | 0x40 in +0x152.
 * The state by kind (0x10014e63..0x10014f30): 1 / 2 / 8 -> 2 (target), 4 -> 7 (patrol round it, 0x10013f00), 0x20 / 0x100 ->
 * 8 (go to it), 0x2000 -> 4 (flee it), 0x1000 -> 0 after the nuke at the member (0x10047020) - never reached: a 0x1000
 * node succeeds the moment it is ready (0x1000a1d0 LAB_1000a621 with its test flag still true) before 0x1000a9b0 picks
 * the current node, and kinds 0x20 / 0x2000 test an uninitialised flag in 0x10013c40 (taken as done, below). The target
 * code goes to +0x14c and +0x14e alike (0x10013e00 -> 0x10012a00): the movement (0x100130f0) heads for it, the aim
 * (0x100231a0) and the weapons' window (0x100232b0) take it - a nav point or a thing as much as a unit (pick_enemy). */
/* a task target (the node's code: 0x20000 | unit + 1 (0 the player), 0x10000 | nav point, 0x40000 | thing): where it is
 * (a thing: its box's centre - the engine's object +0x34 is its world bounding centre, 0x10029c10) and the reference
 * range 0x10013450 gives it: a nav point its radius (at least 100 cm), a unit or a thing 100 m. 0: gone (a destroyed
 * unit or thing, or none) */
/* a thing's point (DOS 0x367f0 = GBL MW2.EXE 0x37210, the same code; engine 0x100257a0; from the radar 0x11c40 (GBL the
 * same), the target update and the guidance): its OBJ entry's object (+0x1c: set for every object loaded, freed only while
 * hidden) gives its world bounding centre +0x34..+0x3c - the local vertex box's middle through the node's placement; only
 * without an object the node's +0x60..+0x68 (0x1df60 = GBL 0x1e1b0), the model's origin. 0: no such thing, destroyed
 * (flag 4) or hidden */
static int thing_point(const msim *s, int b, float p[3])
{
    const mech3d_part *pp;
    if (!s->world || b < 0 || b >= s->bld_count || s->bld[b].hp <= 0) return 0;
    if (s->bld[b].intact < 0 || s->bld[b].intact >= s->world->part_count) return 0;
    pp = &s->world->parts[s->bld[b].intact];
    if (pp->hidden) return 0;
    p[0] = (float)pp->pos[0]; p[1] = (float)pp->pos[1]; p[2] = (float)pp->pos[2];
    if (pp->model.object_count > 0 && pp->model.objects[0].vert_count > 0) {
        const wtb_object *o = &pp->model.objects[0];
        float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        float c[3];
        int v, j;
        for (v = 0; v < o->vert_count; v++) {
            const float q[3] = {(float)o->verts[v].x, (float)o->verts[v].y, (float)o->verts[v].z};
            for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
        }
        for (j = 0; j < 3; j++) c[j] = (mn[j] + mx[j]) * 0.5f;
        if (pp->has_rot) {   /* (as part_vertex) */
            const float *R = pp->rot;
            for (j = 0; j < 3; j++) p[j] = R[j * 3] * c[0] + R[j * 3 + 1] * c[1] + R[j * 3 + 2] * c[2] + (float)pp->pos[j];
        } else {
            const float cy = cosf(pp->yaw * 3.14159265f / 180.0f), sy = sinf(pp->yaw * 3.14159265f / 180.0f);
            p[0] = cy * c[0] + sy * c[2] + (float)pp->pos[0];
            p[1] = c[1] + (float)pp->pos[1];
            p[2] = -sy * c[0] + cy * c[2] + (float)pp->pos[2];
        }
    }
    return 1;
}
int msim_thing_point(const msim *s, int b, float p[3]) { return thing_point(s, b, p); }
static int task_pos(const msim *s, int code, float p[3], float *range)
{
    int type = code >> 16, idx = code & 0xffff;
    *range = 10000.0f;
    if (type == 2) {
        idx--;
        if (idx < 0) { if (s->player_unit.destroyed) return 0; p[0] = s->player[0]; p[1] = s->player_unit.y; p[2] = s->player[2]; return 1; }
        if (idx >= s->actor_count || !s->armed[idx] || s->units[idx].destroyed) return 0;
        p[0] = (float)s->actors[idx].mech.origin[0]; p[1] = s->units[idx].y; p[2] = (float)s->actors[idx].mech.origin[2];
        return 1;
    }
    if (type == 1) {
        if (idx >= s->nav_count) return 0;
        p[0] = s->navs[idx].x; p[1] = s->navs[idx].y; p[2] = s->navs[idx].z;
        *range = s->navs[idx].radius >= 100.0f ? s->navs[idx].radius : 100.0f;
        return 1;
    }
    if (type == 4) return thing_point(s, idx, p);   /* GBL 0x2a940 -> 0x37210 */
    return 0;
}
/* the unit's own temporary nav points (ai_mind.guard). Leaving state 5 or 7 (0x10013680 -> 0x10013e90) deletes them
 * walking the nav table by index: each deletion (0x1001cb40) shifts the rest down while the index still steps on, so
 * only every other one goes - the 1st, 3rd, 5th ... (the port keeps a unit's points apart from the other units': in the
 * engine's one table another unit's point between two of them takes the skip instead - ASSUMED none) */
static void guard_drop(ai_mind *m) { ai_guard_drop(m); }
/* entering patrol (0x10013790 case 7 -> 0x10013f00): four 30 m nav points (0x1001cab0) at x - R, z - R, x + R, z + R
 * round the target (R = 0x10013450's range; a thing 250 m, 0x46c35000), appended to the table in that order; the goal is
 * the first own point in the table (0x10014050(0x100) -> 0x1001dac0(1) -> 0x1001cca0 from index 1). On arriving (DEFLT
 * state 7: condition 3, the goal within its radius) the rule re-enters state 7 with the target (ref2 0x40 -> +0x14e):
 * exit (every other point deleted) and entry again - so the goal walks -x, -z, +z, -z of the next ring and then stays
 * on the oldest -x point left: a guard round a fixed target ends standing at its x - R point */
static void guard_enter(const msim *s, ai_mind *m, int code)
{
    static const float PX[4] = {-1, 0, 1, 0}, PZ[4] = {0, -1, 0, 1};
    float c[3], r;
    int k;
    if (!task_pos(s, code, c, &r)) return;   /* 0x10013f00: no position, no points */
    if ((code >> 16) == 4) r = 25000.0f;
    for (k = 0; k < 4 && m->guard_n < 16; k++, m->guard_n++) {   /* 0x1001cab0 refuses past 0x80 nav points */
        m->guard[m->guard_n][0] = c[0] + PX[k] * r;
        m->guard[m->guard_n][1] = c[2] + PZ[k] * r;
    }
}
static int node_target_list(const msim *s, const mtbl_node *n, int *code, int max)
{
    int i, c = 0;
    const char *t = n->target;
    if (!t[0] || strcasecmp(t, "NULL") == 0) return 0;
    if (msim_is_player_rec(s, t) && (class_widen(s->player_class) & n->kind) && c < max) code[c++] = 0x20000;
    for (i = 0; i < s->actor_count && c < max; i++)
        if (strcasecmp(s->actors[i].group, t) == 0 && (class_widen(s->actors[i].obj_class) & n->kind)) code[c++] = 0x20000 | (i + 1);
    for (i = 0; i < s->nav_count && c < max; i++)
        if (strcasecmp(s->navs[i].name, t) == 0 && (class_widen(s->navs[i].cls) & n->kind)) code[c++] = 0x10000 | i;
    for (i = 0; s->world && i < s->bld_count && c < max; i++)
        if (strcasecmp(s->world->parts[s->bld[i].intact].rec, t) == 0 && (class_widen((unsigned)s->bld[i].type) & n->kind)) code[c++] = 0x40000 | i;
    return c;
}
static int node_target_done(msim *s, int table, uint32_t kind, int code)   /* 0x10013c40 */
{
    int type = code >> 16, idx = code & 0xffff;
    if (type == 2) idx--;   /* -1 = the player */
    if (kind == 1 || kind == 2 || kind == 4 || kind == 0x1000) return type == 1 ? 0 : tgt_test(s, table, MTBL_K_DESTROY2, type, idx);
    if (kind == 8 || kind == 0x100) return tgt_test(s, table, MTBL_K_SCAN, type, idx);
    return 1;   /* other kinds: the engine's test bit is uninitialised (no enemy star's node uses them) */
}
static int node_state(uint32_t kind, int st)   /* the kind's state test in the count (0x10014ba0) */
{
    switch (kind) {
    case 1: case 2: return st == AI_TARGET || st == AI_ATTACK;
    case 4: return st == AI_PATROL;
    case 8: return st == AI_TARGET;
    case 0x20: case 0x100: case 0x200: case 0x400: return st == AI_GODIRECT;
    case 0x1000: return 1;
    case 0x2000: return st == AI_FLEE;
    default: return 0;
    }
}
static int on_target(const msim *s, int q, int code)   /* +0x14e == the target */
{
    const ai_mind *m = &s->minds[q];
    if ((code >> 16) == 2) return (m->state == AI_TARGET || m->state == AI_ATTACK) ? m->tgt == (code & 0xffff) - 1 : m->node_tgt == code;
    return m->node_tgt == code;
}
static void node_assign(msim *s, int table, int leader)
{
    int cur = table < s->logic.table_count ? s->logic.current[table] : -1;
    const mtbl_node *n;
    int code[40], nt, members = 0, q, k, pick = -1, tcode = 0;
    uint32_t kind;
    if (cur < 0) return;
    n = &s->logic.tables[table].nodes[cur];
    kind = n->kind;
    if (kind == 0 || (kind & 0xe10)) return;
    for (q = 0; q < s->actor_count; q++)
        if (s->actors[q].table == table && s->armed[q] && !s->units[q].destroyed && !(s->powered_down && s->powered_down[q])) members++;
    if (!members) return;
    nt = node_target_list(s, n, code, 40);
    for (k = 0; k < nt && !tcode; k++) {
        int left = n->need ? n->need : members;
        if (node_target_done(s, table, kind, code[k])) continue;
        for (q = 0; q < s->actor_count && left; q++) {
            if (s->actors[q].table != table || !s->armed[q] || s->units[q].destroyed || (s->powered_down && s->powered_down[q])) continue;
            if (on_target(s, q, code[k]) && node_state(kind, s->minds[q].state)) left--;
        }
        if (left) tcode = code[k];
    }
    if (!tcode) return;
    for (q = 0; q < s->actor_count && pick < 0; q++) {
        const ai_mind *m = &s->minds[q];
        if (q == leader || s->actors[q].table != table || !s->armed[q] || s->units[q].destroyed || (s->powered_down && s->powered_down[q])) continue;
        if (m->state == AI_IDLE || (m->state == AI_FOLLOW && !combat_out_of_weapons(&s->units[q]))) pick = q;
    }
    if (pick < 0) {
        if (s->minds[leader].state != AI_IDLE || combat_out_of_weapons(&s->units[leader])) return;
        pick = leader;
    }
    {
        ai_mind *m = &s->minds[pick];
        int unit = (tcode >> 16) == 2, st = (kind == 1 || kind == 2 || kind == 8) ? AI_TARGET : kind == 4 ? AI_PATROL :
                                             (kind == 0x100 || kind == 0x20) ? AI_GODIRECT : -1;   /* (0x2000 -> 4 and
                                                                                   * 0x1000 never get here: above) */
        if (st < 0) return;
        m->lock_bits |= n->lock == 1 ? 2 : n->lock == 2 ? 1 : 0;   /* +0x152 |= 0x100146e0(+0xb7) | 0x40, whatever follows */
        /* 0x10013d40: with a state pushed (+0x140 = 1) the (state, target) pair is written to slot +0x140 (+0x12c) - the
         * pop reads slot +0x140 - 1 (+0x128): the assignment is lost */
        if (m->counter) return;
        if (!ai_allows(&s->ai, m, st)) return;                      /* 0x10013e00 -> 0x10013d90 */
        if (getenv("MW2_DEBUG_NODE_TASKS")) {   /* TEST ONLY */
            float tp[3] = {0, 0, 0}, tr = 0;
            task_pos(s, tcode, tp, &tr);
            fprintf(stderr, "node task %.2f table %d kind %#x actor %d (%s) state %d -> %d target %#x %s at %.0f,%.0f,%.0f range %.0f\n", s->now / 1000.0,
                    table, (unsigned)kind, pick, s->actors[pick].name, m->state, st, (unsigned)tcode, n->target, tp[0], tp[1], tp[2], tr);
        }
        if (m->state == AI_FOLLOW || m->state == AI_PATROL) guard_drop(m);   /* exit 0x10013680 cases 5 / 7 -> 0x10013e90 */
        m->node_tgt = tcode;
        m->prev_state = m->state; m->state = st; m->target = st == AI_TARGET; m->tgt = unit && st == AI_TARGET ? (tcode & 0xffff) - 1 : -2;
        m->to_navref = 0;
        if (st == AI_TARGET) m->next_fire_tick = target_fire_deadline(s);
        if (st == AI_PATROL) guard_enter(s, m, tcode);                       /* entry case 7 -> 0x10013f00 */
        ai_wake(s, pick);
    }
}

static float wrap180(float a)
{
    while (a > 180) a -= 360;
    while (a < -180) a += 360;
    return a;
}

static void combat_step(msim *s, int32_t prior_time);
static int player_power_step(msim *s);
static void combat_actor_step(msim *s, int i, int32_t dt_ms, int32_t frame_ticks);
static void player_aim_scan(msim *s);
static void unit_jet_effects(msim *s, int i, int32_t frame_ticks);
static void terrain_release(void *t);
static float wrap180(float a);
static int los_blocked(const msim *s, float x0, float y0, float z0, float x1, float y1, float z1, int target_thing);
static int jump_line_clear(const msim *s, int i, int who, float y, const float to[3]);
static int fire_line_blocked(const msim *s, int i, int who, int thing, const float to[3]);
static void avoid_obstacles(msim *s, int i, ai_mind *m, float goal_bearing, float previous_turn, float previous_throttle);
struct attack_avoid_ctx { msim *sim; int actor; };
static int attack_avoid_obstacles(void *context, ai_mind *mind, float bearing, float turn, float throttle);
static unsigned rnd_ms(unsigned *x);
static unsigned rnd_ms(unsigned *x) { *x = *x * 1103515245u + 12345u; return (*x >> 16) & 0x7FFF; }
/* GBL 0x4aed0 seeds 127 entries with srand(0). The cursor in 0x4af60 wraps. */
static unsigned dos_roll(void *context, unsigned limit)
{
    msim *s = context;
    if (!limit) return 0;
    const unsigned value = rnd_ms(&s->dos_rng);
    if (s->boot_frame < 4 && getenv("MW2_STARTUP_TRACE"))
        fprintf(stderr, "startup draw %u limit %u value %u\n", s->dos_rng_index, limit, value % limit);
    if (++s->dos_rng_index == 127) {
        s->dos_rng_index = 0;
        s->dos_rng = 0;
    }
    return value % limit;
}

int msim_sound_rate(msim *s)
{
    /* The brief startup pass accounts for its sound draws alongside
     * the power-up rolls, including when no audio device is present. */
    return s->boot_frame > 3 ? sfx_pitch_rate(dos_roll(s, 10)) : 0;
}

int msim_object_sound_rate(msim *s) { return sfx_pitch_rate(dos_roll(s, 10)); }

unsigned msim_display_roll(msim *s) { return dos_roll(s, 10); }

static unsigned startup_ticks(msim *s) { return 0x444u + dos_roll(s, 0x16cu); }
static unsigned ms_roll(void *ctx, unsigned n) { return n ? (unsigned)rnd_ms((unsigned *)ctx) % n : 0; }


/* GBL 0x4aed0 builds the Gaussian table after drawing the 127 uniform
 * entries. 0x4afa0 walks the Gaussian table with its own cursor. */
static int32_t dos_gauss(msim *s)
{
    if (s->dos_gauss_index == 0) {
        s->dos_gauss_rng = 0;
        for (int i = 0; i < 127; i++) (void)rnd_ms(&s->dos_gauss_rng);
    }
    int total = 0;
    for (int i = 0; i < 30; i++) total += (int)rnd_ms(&s->dos_gauss_rng);
    if (++s->dos_gauss_index == 127) s->dos_gauss_index = 0;
    return (int32_t)((total * (2.0 * sqrt(90.0) / (30.0 * 32767.0)) - sqrt(90.0)) * 1024.0);
}

static int32_t debris_gravity(const msim *s)
{
    return combat_gravity_fixed(s->planet.gravity_g > 0.0f ? s->planet.gravity_g : 1.0f);
}

/* GBL 0x2b770 launches sideways, then up, using the planet's gravity
 * multiplier. Rotation speed is independent of gravity. */
enum { DEBRIS_MOTION_SLOTS = 128, DEBRIS_PART_SLOTS = 128 };

/* GBL 0x2b690 gives a new body the first free motion slot. A settled
 * piece frees this slot while its separate geometry stays visible. */
static int launch_debris(msim *s, msim_debris *d, int32_t until)
{
    unsigned char used[DEBRIS_MOTION_SLOTS] = {0};
    for (int i = 0; i < s->debris_count; i++)
        if (s->debris[i].moving) used[s->debris[i].motion_slot] = 1;
    int slot = 0;
    while (slot < DEBRIS_MOTION_SLOTS && used[slot]) slot++;
    if (slot == DEBRIS_MOTION_SLOTS) return 0;

    const int32_t scaled_gravity = debris_gravity(s) * 1024 / 0x794;
    const int32_t divisor = scaled_gravity > 0 ? scaled_gravity : 1;
    const int axis_order[3] = {0, 2, 1};
    for (int i = 0; i < 3; i++) {
        const int axis = axis_order[i];
        const int32_t draw = dos_gauss(s) + (axis == 1 ? 1024 : 0);
        const int64_t scaled = (int64_t)draw * 65536 / divisor;
        d->v[axis] = (float)((scaled * 0x57e98 + 32768) >> 16) / 65536.0f;
    }
    for (int axis = 0; axis < 3; axis++)
        d->spin[axis] = (float)(dos_gauss(s) * 0x7e98 / 1024) / 65536.0f;
    for (int axis = 0; axis < 3; axis++) d->p[axis] = floorf(d->p[axis] + 0.5f);
    d->until = until;
    d->moving = 1;
    d->motion_slot = slot;
    return 1;
}

static void detach_part(msim *s, const mech3d_part *part, int kind, int owner, int index, int repr, int32_t now)
{
    int detached = 0;
    for (int i = 0; i < s->debris_count; i++) detached += s->debris[i].kind >= 2;
    if (detached >= DEBRIS_PART_SLOTS) return;
    msim_debris *d = &s->debris[s->debris_count++];
    *d = (msim_debris){.kind = kind, .actor = owner, .part = index, .repr = repr, .hp = 0x100000};
    for (int axis = 0; axis < 3; axis++) d->p[axis] = (float)part->pos[axis];
    if ((part->objtype & 0xf0) != 0x70) {
        const wtb_object *object = &part->model.objects[0];
        mech3d_dos_model_sphere(object, d->sphere);
    }
    if (part->has_rot) {
        for (int i = 0; i < 9; i++) d->rotation[i] = (int32_t)llround((double)part->rot[i] * (1 << 29));
    } else {
        const int32_t yaw = (int32_t)lrintf(part->yaw * 65536.0f);
        const int32_t cos_yaw = dos_cos(yaw), sin_yaw = dos_sin(yaw);
        const int32_t rotation[9] = {cos_yaw, 0, sin_yaw, 0, 1 << 29, 0, -sin_yaw, 0, cos_yaw};
        memcpy(d->rotation, rotation, sizeof d->rotation);
    }
    if (!launch_debris(s, d, now + 0xe38)) s->debris_count--;
}

void msim_debris_rotation(const msim_debris *d, float rotation[9])
{
    const float scale = (d->kind < 2 ? 2.0f : 1.0f) / (1 << 29);
    for (int i = 0; i < 9; i++) rotation[i] = (float)d->rotation[i] * scale;
}

/* GBL 0x1e390 builds the frame's rotation from its pitch, yaw and roll
 * changes, then 0x3bc9c multiplies it on the right of the current pose. */
static void debris_turn(msim_debris *d, const int32_t spin[3], int32_t ticks)
{
    const int32_t x = spin[0] * ticks, y = spin[1] * ticks, z = spin[2] * ticks;
    const int64_t sx = dos_sin(x), sy = dos_sin(y), sz = dos_sin(z);
    const int64_t cx = dos_cos(x), cy = dos_cos(y), cz = dos_cos(z);
    int64_t delta[9] = {dos_r29(cz * cy) + dos_r29(dos_r29(sz * sx) * sy), 0, dos_r29(cx * sy),
                        dos_r29(cx * sz), 0, -sx,
                        dos_r29(dos_r29(cy * sz) * sx) - dos_r29(cz * sy), 0, dos_r29(cx * cy)};
    delta[1] = dos_r29(delta[5] * delta[6] - delta[8] * delta[3]);
    delta[4] = dos_r29(delta[8] * delta[0] - delta[2] * delta[6]);
    delta[7] = dos_r29(delta[2] * delta[3] - delta[5] * delta[0]);
    int32_t rotation[9];
    for (int row = 0; row < 9; row += 3)
        for (int col = 0; col < 3; col++)
            rotation[row + col] = (int32_t)dos_r29(d->rotation[row] * delta[col] + d->rotation[row + 1] * delta[3 + col] +
                                                   d->rotation[row + 2] * delta[6 + col]);
    memcpy(d->rotation, rotation, sizeof rotation);
}

static void spawn_debris(msim *s, int count, const float p[3])
{
    /* (not gated by CHUNKY EXPLOSIONS: the engine reads that only when instantiating GT 0x8000 debris nodes, 0x100254ad) */
    int32_t now = (int32_t)((int64_t)s->now * 182 / 1000);
    const int slots = s->fxd && s->fxd->slots[0x0b] < 32 ? s->fxd->slots[0x0b] : 32;
    uint32_t used = 0;
    for (int k = 0; k < s->debris_count; k++) {
        const msim_debris *d = &s->debris[k];
        if (d->kind < 2 && (unsigned)d->part < 32) used |= 1u << d->part;
    }
    /* MW2_SHT1 has 32 chunk objects, separate from their shared motion slots. */
    for (int slot = 0; slot < slots && count > 0 && s->debris_count < MSIM_MAX_DEBRIS; slot++) {
        if (used & (1u << slot)) continue;
        msim_debris *d = &s->debris[s->debris_count++];
        *d = (msim_debris){.kind = slot & 1, .part = slot,
                          .rotation = {1 << 29, 0, 0, 0, 1 << 29, 0, 0, 0, 1 << 29}};
        if (s->fxd) memcpy(d->sphere, s->fxd->chunk_sphere[slot], sizeof d->sphere);
        memcpy(d->p, p, sizeof d->p);
        if (!launch_debris(s, d, now + fx_duration(0x0b))) {
            s->debris_count--;
            break;
        }
        count--;
    }
}

/* an effect through 0x10045d00: types 3 and 4 (the missile family - every sub-type: ground 0x0c, player 0x11, structure
 * 0x13 / 0x14) also throw a 0x10b, four chunks (0x10045dcc / 0x10045e1c set the follow-up, 0x100463de), but only when
 * the effect itself was placed (a refused one - a neighbour within 5 m, a full pool - returns before it) */
/* TEST ONLY (MW2_AIM_TRACE): a player shot's impact against the reticle's line (the eye along the aim): the angle off
 * it seen from the eye (deg), and the miss distance from the line (cm) */
static void aim_trace(const msim *s, const msim_shot *sh, const char *what, const float p[3])
{
    const float *d = sh->aim_d;
    float ay = atan2f(d[0], d[2]), v[3], t, m[3], ml, vl;
    int k;
    if (!getenv("MW2_AIM_TRACE") || !s->player_eye_ok) return;
    for (k = 0; k < 3; k++) v[k] = p[k] - sh->aim_o[k];
    t = v[0] * d[0] + v[1] * d[1] + v[2] * d[2];
    for (k = 0; k < 3; k++) m[k] = v[k] - d[k] * t;
    ml = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]); vl = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    printf("AIMHIT now=%d %s range=%.0f off_deg=%.3f miss_cm=%.0f right=%.0f up=%.0f conv=%.0f w=%d\n", (int)s->now, what, t, vl > 0 ? asinf(ml / vl) * 180.0f / 3.14159265f : 0.0f, ml,
           m[0] * cosf(ay) - m[2] * sinf(ay), m[1], s->player_conv, sh->weapon);
}
static int missile_fx(int weapon)
{
    int v = combat_weapon_visual(weapon);
    if (v >= 0 && ((v & 0xff) == 0x22 || (v & 0xff) == 0x23)) return 1;   /* GBL 0x52040: 0x22 / 0x23 go the missiles' way (0x52125: the 0x10b chunks too) */
    return v >= 0 && ((v & 0xff) == 3 || (v & 0xff) == 4);
}
/* GBL 0x52040: start an effect in the pool - the first free slot of the type whose object exists (+0x14 is 1 for every
 * type), none when no live effect of the type is free or the type has no slot in the mission's pool records at all (a scene
 * whose pool lacks it: zackSHT1 / petesht1 have no burning 10 / Arrow IV 35 ...), nor with neighbours of the type within
 * 5 m (fx_spawn); an effect that follows its object (flags 1) rides the unit struck (0x39410 -> 0x1e870) for its whole
 * time, elsewhere 0xb6 ticks. Then the front end's on_effect with fx_index = the entry. Returns the entry, -1 refused (also
 * s->fx_refused). Without the pool loaded: on_effect decides (fx_refused) */
static int effect_sound(msim *s, int type)
{
    /* FX table +0x0c. The ground impact is the only probabilistic sound. */
    if (type == 9 && dos_roll(s, 100) >= 10) return -1;
    return fx_sound(type);
}

static int fx_start(msim *s, int type, const float p[3])
{
    int fi = -1;
    s->fx_refused = 0;
    if (s->fxd && s->fxw) {
        fi = fx_spawn(s->fxw, s->fxd, type, p, sim_ticks(s));
        if (fi < 0) {
            if (getenv("MW2_AREA_TRACE")) fprintf(stderr, "fxrefused %.2f type %d (pool slots %d)\n", s->now / 1000.0, type, type >= 0 && type < FX_TYPES ? s->fxd->slots[type] : 0);   /* TEST ONLY */
            s->fx_refused = 1; return -1;
        }
        s->fxw->e[fi].has_rot = s->fx_rot_ok;
        if (s->fx_rot_ok) memcpy(s->fxw->e[fi].rot, s->fx_rot, sizeof s->fxw->e[fi].rot);
        if (fx_flags(type) & 1) {
            if (s->fx_follow >= -1) {
                s->fxw->e[fi].follow = s->fx_follow;
                s->fxw->e[fi].follow_node = s->fx_follow_node;
                msim_follow_effect(s, s->fx_follow, s->fx_follow_node, s->fxw->e[fi].pos);
            } else s->fxw->e[fi].end = s->fxw->e[fi].start + 0xb6;
        }
        /* 0x523a8 adds these ticks back. An effect keeps them if the
         * pool pass has already visited its slot. */
        if (s->fx_stepped || fi < s->fx_pool_cursor) s->fxw->e[fi].end += s->fx_frame_ticks;
    }
    s->fx_index = fi;
    const int sound = effect_sound(s, type);
    if (s->on_effect) s->on_effect(s->shot_user, type, p, sound);
    s->fx_index = -1;
    return s->fx_refused ? -1 : fi;
}
static void effect(msim *s, int type, const float p[3], int chunks)
{
    int fi = fx_start(s, type, p);
    if (s->fx_refused) return;
    if (chunks) spawn_debris(s, 4, p);
    if (type >= 0 && type < FX_TYPES && fx_damaging(type) && fi < 0 &&
        s->area_count < (int)(sizeof s->area / sizeof s->area[0])) {
        struct msim_area *a = &s->area[s->area_count++];
        a->type = type; memcpy(a->pos, p, sizeof a->pos);
        a->r = 0.0f;
        a->age = -s->fx_frame_ticks;
        a->duration = (fx_flags(type) & 1) && s->fx_follow < -1 ? 0xb6 : fx_duration(type);
        a->follow = fx_flags(type) & 1 ? s->fx_follow : -2;
        a->follow_node = s->fx_follow_node;
    }
    if (type >= 0 && type < FX_TYPES && fx_damaging(type) && getenv("MW2_AREA_TRACE")) {
        const int slot = fi >= 0 ? s->fxw->e[fi].slot : -1;
        const float radius = (unsigned)slot < 32 ? s->fxd->radius[type][slot] : 0.0f;
        fprintf(stderr, "area %.2f type %d slot %d r %.0f at %.0f %.0f %.0f end +%d\n",
                s->now / 1000.0, type, slot, (double)radius, p[0], p[1], p[2], fx_duration(type));
    }
}

static int projectile_impact(msim *s, int weapon, int flags, const float p[3])
{
    const int visual = combat_weapon_visual(weapon);
    if (visual == 0x0b) {
        /* GBL 0x522e5 sends slug impacts directly to the chunk pool. */
        const int unit_hit = flags & FX_HIT_UNIT;
        const int count = unit_hit && combat_weapon_kind(weapon) == 7 ? 16 :
                          (flags & (FX_HIT_UNIT | FX_HIT_STRUCT)) ? 4 : 8;
        spawn_debris(s, count, p);
        return -1;
    }
    const int type = fx_impact_type(visual, flags);
    if (type >= 0) effect(s, type, p, missile_fx(weapon));
    return type;
}
static float oct_len(float x, float y, float z);
static int32_t approx_len3_dos(int32_t a, int32_t b, int32_t c);
static void part_vertex(const mech3d_part *p, const wtb_vertex *v, float out[3]);
static int thing_model_radius(const mech3d_part *p);
static void building_damage(msim *s, int b, float dmg, int owner, const float at[3]);

static int32_t area_distance(const float a[3], const float b[3])
{
    return approx_len3_dos((int32_t)lrintf(a[0] - b[0]), (int32_t)lrintf(a[1] - b[1]),
                           (int32_t)lrintf(a[2] - b[2]));
}

static void debris_centre(const msim_debris *d, int32_t centre[3])
{
    for (int axis = 0; axis < 3; axis++) {
        const int32_t *row = &d->rotation[3 * axis];
        const int64_t offset = (int64_t)row[0] * d->sphere[0] + (int64_t)row[1] * d->sphere[1] +
                               (int64_t)row[2] * d->sphere[2];
        centre[axis] = (int32_t)d->p[axis] + (int32_t)dos_r29(offset);
    }
}

/* GBL 0x2bc80 destroys a detached part only once its hit points go below zero. */
static void debris_damage(msim *s, int index, int32_t damage)
{
    msim_debris *d = &s->debris[index];
    d->hp -= damage;
    if (d->hp >= 0) return;
    int32_t centre[3];
    debris_centre(d, centre);
    const float position[3] = {(float)centre[0], (float)centre[1], (float)centre[2]};
    s->debris_count--;
    memmove(d, d + 1, (size_t)(s->debris_count - index) * sizeof *d);
    effect(s, 7, position, 0);
}

/* GBL 0x2c180 uses a squared distance and the rounded whole-point
 * area damage for the separate list of detached parts. */
static void debris_area_damage(msim *s, const float centre[3], int32_t radius, int32_t damage)
{
    if (damage <= 0) return;
    for (int i = s->debris_count - 1; i >= 0; i--) {
        const msim_debris *d = &s->debris[i];
        if (d->kind < 2 || d->sphere[3] <= 0) continue;
        int32_t position[3];
        debris_centre(d, position);
        const int64_t x = (int64_t)position[0] - (int32_t)centre[0];
        const int64_t y = (int64_t)position[1] - (int32_t)centre[1];
        const int64_t z = (int64_t)position[2] - (int32_t)centre[2];
        const int64_t reach = (int64_t)radius + d->sphere[3];
        const int64_t distance = x * x + y * y + z * z;
        if (distance < reach * reach || (uint32_t)(distance - reach * reach) == 0)
            debris_damage(s, i, damage);
    }
}

/* GBL 0x52900 and 0x52a70 iterate from the last unit and structure to
 * the first. A wreck that has already broken apart takes no damage. */
static void damage_area(msim *s, const float centre[3], int32_t radius, int64_t damage, int64_t heat, int hit_units)
{
    for (int i = s->actor_count - 1; hit_units && i >= -1; i--) {
        if ((i >= 0 && !s->armed[i]) || msim_wreck_scattered(s, i)) continue;
        combat_unit *unit = i < 0 ? &s->player_unit : &s->units[i];
        const float pos[3] = {i < 0 ? s->player[0] : (float)s->actors[i].mech.origin[0], msim_unit_centre_y(s, i),
                              i < 0 ? s->player[2] : (float)s->actors[i].mech.origin[2]};
        const float unit_radius = i < 0 ? s->player_radius : s->radius ? s->radius[i] : 450.0f;
        if (area_distance(pos, centre) >= (int32_t)unit_radius + radius) continue;
        const int64_t applied = unit->destroyed && !unit->intact_out ? damage * 2 : damage;
        combat_damage_at(unit, (float)(applied >> 2) / 65536.0f, 1, &s->rng);
        for (int loc = 2; loc <= 8; loc++) combat_damage_at(unit, (float)applied / 65536.0f, loc, &s->rng);
        if (heat > 0 && !unit->no_heat && !unit->destroyed) unit->heat_input += (float)heat / 65536.0f;
    }
    const int dmg = (int)((damage + 32768) >> 16);
    for (int i = s->bld_count - 1; i >= 0; i--) {
        float pos[3];
        if ((dmg <= 0 && (s->bld[i].type & 0xf0) != 0xb0) || !thing_point(s, i, pos)) continue;
        const int model_radius = thing_model_radius(&s->world->parts[s->bld[i].intact]);
        if (area_distance(pos, centre) < radius + model_radius) building_damage(s, i, (float)dmg, -2, pos);
    }
    debris_area_damage(s, centre, radius, dmg);
}

/* GBL 0x53010 starts an expanding damage wave even when the current
 * scene has no free slot for the accompanying 0x16 effect. */
void msim_cheat_blast(msim *s, int target)
{
    if (target < 0 || target >= s->actor_count) return;
    s->cheat_blast.centre[0] = (float)s->actors[target].mech.origin[0];
    s->cheat_blast.centre[1] = msim_unit_centre_y(s, target);
    s->cheat_blast.centre[2] = (float)s->actors[target].mech.origin[2];
    s->cheat_blast.limit = 400000;
    if (s->fxd && s->fxd->slots[0x16] > 0) {
        const int last = s->fxd->slots[0x16] < 32 ? s->fxd->slots[0x16] - 1 : 31;
        const int32_t radius = (int32_t)s->fxd->radius[0x16][last];
        if (radius > 0) s->cheat_blast.limit = radius * 100;
    }
    s->cheat_blast.radius = 0;
    s->cheat_blast.ticks_left = fx_duration(0x16) * 2;
    effect(s, 0x16, s->cheat_blast.centre, 0);
}

/* GBL 0x530d0 advances the independent cheat blast before the effect pool. */
static void cheat_blast_step(msim *s, int32_t ticks)
{
    if (s->cheat_blast.ticks_left <= 0 || ticks <= 0) return;
    s->cheat_blast.radius += ticks * 200;
    if (s->cheat_blast.radius > s->cheat_blast.limit) s->cheat_blast.radius = s->cheat_blast.limit;
    damage_area(s, s->cheat_blast.centre, s->cheat_blast.radius, (int64_t)ticks * 0x1000, 0, 1);
    s->cheat_blast.ticks_left -= ticks;
}

/* GBL 0x52ec0 warms nearby units from visible scenery fire cards.
 * The cockpit uses this heat after the effect pass on the same frame. */
static void scenery_fire_heat(msim *s, int32_t ticks)
{
    if (!s->world || s->player_unit.no_heat || ticks <= 0) return;
    for (int k = 0; k < s->world->part_count; k++) {
        const mech3d_part *fire = &s->world->parts[k];
        const int32_t radius = fire->dos_sphere[3] * 2;
        if (fire->hidden || (fire->objtype & 0xf0) != 0x10 || radius <= 0) continue;
        const wtb_vertex local = {.x = fire->dos_sphere[0], .y = fire->dos_sphere[1], .z = fire->dos_sphere[2]};
        float centre[3];
        if (s->cam_ok) {
            mech3d_part posed = *fire;
            posed.has_rot = 0;
            posed.yaw = mech3d_heading(s->cam_eye[0] - (float)fire->pos[0], s->cam_eye[2] - (float)fire->pos[2]);
            part_vertex(&posed, &local, centre);
        } else {
            part_vertex(fire, &local, centre);
        }
        for (int axis = 0; axis < 3; axis++) centre[axis] = (float)lrintf(centre[axis]);
        for (int i = s->actor_count - 1; i >= -1; i--) {
            combat_unit *unit = i < 0 ? &s->player_unit : &s->units[i];
            if (unit->destroyed || (i >= 0 && !s->armed[i])) continue;
            const float pos[3] = {i < 0 ? s->player[0] : (float)s->actors[i].mech.origin[0], msim_unit_centre_y(s, i),
                                  i < 0 ? s->player[2] : (float)s->actors[i].mech.origin[2]};
            const int32_t unit_radius = (int32_t)(i < 0 ? s->player_radius : s->radius ? s->radius[i] : 450.0f);
            const int32_t distance = area_distance(pos, centre);
            const int32_t reach = unit_radius + radius;
            if (distance < reach) {
                const int32_t heat = (radius - (int32_t)((int64_t)distance * radius / reach)) >> 3;
                unit->heat_input += (float)((int64_t)heat * ticks) / 65536.0f;
            }
        }
    }
}

/* 0x10046490, every frame: each live effect of a damaging type, with SPLASH DAMAGE on (DAT_1024ac6c + 2), calls
 * 0x10046700(pos, radius, 1/256): every unit whose position (object +0x50..+0x58: its centre, the feet + the MGEO centre
 * height controller +0xcc - 0x10019fad / 0x10019db8, as the missile guidance's aim point) is nearer the effect than its contact
 * radius (controller +0xe8) + the effect's radius takes ticks / 256 on each location 2-8 and half that on the head
 * (location 1; DOS MW2.EXE 0x517c0, the same loop over 0x26270: a quarter, and the distance as the octagonal estimate
 * (4 x max + mid + min) / 4 of the axis offsets) through 0x100171d0 (so a CT share spreads as a hit's); a unit in
 * state 4 (destroyed: its own death explosion, the wreck's blasts) twice that (x DAT_102485f8 = 2) - 0x100171d0 has no state test, so a wreck loses
 * locations (blown off) and its bins cook off. Skipped: controller +0x10c bit 0x100 (a wreck blown apart,
 * 0x1000c4d0) and state 5 counts once (an ejected unit stands intact). Then the effect's life runs down
 * by the ticks (it ends at <= 0) */
/* GBL 0x52670, every frame, each live effect of a damaging type (+0x18): one that follows its object (flags 1) takes the
 * object's position (0x1e1b0); its reach is the effect object's radius (+0x40), but the nuke's (0x16) grows by 0x1c cm and
 * Arrow IV's (0x23) by 0x18 cm a tick of its age. With SPLASH DAMAGE on - or always for 0x16 and 0x23 - 0x52900 then hits
 * every unit whose octagonal distance (4 max + mid + min) >> 2 from the effect is under its radius (+0xec) + the reach:
 * the effect's +0x20 x ticks (16.16) on locations 2-8 and a quarter on the head (a unit in state 4: twice that), its +0x24
 * x ticks added to the unit's heat (+0x98). Structures (0x52a70) take rounded whole points independently of the
 * splash setting. Then the life runs down by the ticks. */
void msim_follow_effect(const msim *s, int follow, int node, float pos[3])
{
    if (follow < -1 || follow >= s->actor_count) return;
    if (node >= 0) {
        const mech3d *model = follow >= 0 ? &s->actors[follow].mech :
                              s->player_cockpit && s->pl_pit_ok ? &s->pl_pit : &s->pl_mech;
        for (int i = 0; i < model->part_count; i++) {
            const mech3d_part *part = &model->parts[i];
            if (part->node != node || part->hidden) continue;
            for (int j = 0; j < 3; j++) pos[j] = (float)part->pos[j];
            return;
        }
    }
    if (follow == -1) {
        pos[0] = s->player[0]; pos[2] = s->player[2];
    } else {
        pos[0] = (float)s->actors[follow].mech.origin[0];
        pos[2] = (float)s->actors[follow].mech.origin[2];
    }
    pos[1] = msim_unit_centre_y(s, follow);
}

static void area_effect_damage(msim *s, int type, const float pos[3], int32_t radius, int32_t age, int32_t ticks)
{
    if (type == 0x16) radius = age * 28;
    else if (type == 0x23) radius = age * 24;
    damage_area(s, pos, radius, (int64_t)ticks * fx_damage16(type), (int64_t)ticks * fx_heat16(type),
                s->splash || type == 0x16 || type == 0x23);
}

static void gbl_area_damage(msim *s, int32_t frame_ticks)
{
    if (frame_ticks <= 0) return;
    /* 0x52695 visits slots in load order. Later slots can be started by
     * an explosion in this pass, and freed slots can be reused at once. */
    if (s->fxw) {
        const int32_t now = sim_ticks(s);
        for (int k = 0; k < FX_LIVE; k++) {
            fx_live *effect = &s->fxw->e[k];
            if (!effect->alive) continue;
            s->fx_pool_cursor = k + 1;
            msim_follow_effect(s, effect->follow, effect->follow_node, effect->pos);
            if (fx_damaging(effect->type)) {
                const int type = effect->type;
                const int duration = (fx_flags(type) & 1) && effect->follow < -1 ? 0xb6 : fx_duration(type);
                const int32_t age = duration - (effect->end - now + frame_ticks);
                const int32_t radius = s->fxd && (unsigned)effect->slot < 32 ?
                    (int32_t)s->fxd->radius[type][effect->slot] : 0;
                area_effect_damage(s, type, effect->pos, radius, age, frame_ticks);
            }
            if (now >= effect->end) effect->alive = 0;
        }
        s->fx_pool_cursor = 0;
    }
    const int active_count = s->area_count;
    int kept = 0;
    for (int k = 0; k < active_count; k++) {
        struct msim_area *a = &s->area[k];
        msim_follow_effect(s, a->follow, a->follow_node, a->pos);
        area_effect_damage(s, a->type, a->pos, (int32_t)a->r, a->age, frame_ticks);
        a->age += frame_ticks;
        if (a->age < a->duration) s->area[kept++] = *a;
    }
    const int added = s->area_count - active_count;
    if (added) memmove(s->area + kept, s->area + active_count, (size_t)added * sizeof s->area[0]);
    s->area_count = kept + added;
}

/* GBL 0x52670 updates effects after projectile impacts and before the
 * weapon controllers. A projectile sees slots still in use on this pass. */
static void effect_step(msim *s, int32_t frame_ticks)
{
    cheat_blast_step(s, frame_ticks);
    scenery_fire_heat(s, frame_ticks);
    gbl_area_damage(s, frame_ticks);
    s->fx_stepped = 1;
}

/* a bin explosion (0x100167b0, the count not 0): explosion 7 at the location's node (0x1000fec0 / 0x1000f760 ->
 * 0x10045c30) - a damaging effect type (0x1025b180), so it hurts every location of the units round it, the exploding
 * one too (area_damage): the node 0x1000fec0 finds - the first in the tree whose model's group (+0x16) is the
 * location, else the centre torso's - at its object's world bounding centre (0x1000f760 -> 0x10029890: the box middle of the part's vertices placed
 * by the node, mech3d_group_point) */
static void ammo_booms(msim *s)
{
    int u;
    for (u = -1; u < s->actor_count; u++) {
        combat_unit *cu = u < 0 ? &s->player_unit : &s->units[u];
        const mech3d *m = u < 0 ? &s->pl_mech : msim_unit_hull(s, u);   /* its node objects: the drawn representation's */
        float o[3], p[3], h;
        int loc = cu->ammo_boom_loc;
        if (!loc) continue;
        cu->ammo_boom_loc = 0;
        if (u >= 0 && !s->armed[u]) continue;
        o[0] = u < 0 ? s->player[0] : (float)s->actors[u].mech.origin[0];
        o[1] = cu->y;
        o[2] = u < 0 ? s->player[2] : (float)s->actors[u].mech.origin[2];
        h = u < 0 ? s->player_facing : s->actors[u].mech.heading;
        if (mech3d_group_point(m, loc, o, h, p) != 0) continue;   /* no such node: no explosion (0x100167b0) */
        effect(s, 7, p, 0);
    }
}

struct detach_tree {
    msim *sim;
    const mech3d *model;
    int unit, repr;
    int32_t now;
    unsigned gone;
    int child[MECH3D_MAX_NODES], next[MECH3D_MAX_NODES], part[MECH3D_MAX_NODES];
};

static void pose_hull(mech3d *dst, const mech3d *src)
{
    memcpy(dst->origin, src->origin, sizeof dst->origin);
    dst->heading = src->heading;
    dst->twist = src->twist;
    dst->tilt = src->tilt;
    dst->gun_pitch = src->gun_pitch;
    dst->pose_off = src->pose_off;
    mech3d_pose(dst, src->pose_anim, src->pose_t);
}

/* GBL inserts each OBJ at the head of its parent's children. Keep that
 * order for both the location lookup and the release walk (0x1eaa0, 0x2b9c0). */
static int init_detach_tree(struct detach_tree *tree, msim *s, int unit)
{
    int repr;
    if (unit < 0) {
        if (s->player_unit.destroyed && !s->player_unit.intact_out && s->pl_wreck_ok) {
            pose_hull(&s->pl_wreck, &s->pl_mech);
            repr = 1;
        } else repr = s->pl_pit_ok && s->player_cockpit ? 4 : 0;
    } else {
        repr = msim_unit_repr(s, unit);
        if (s->units[unit].destroyed && !s->units[unit].intact_out) {
            repr = pose_unit_lod(s, unit, 1);
            if (s->col_repr) s->col_repr[unit] = (unsigned char)repr;
        }
    }
    *tree = (struct detach_tree){.sim = s, .unit = unit, .repr = repr, .now = sim_ticks(s),
                                 .gone = s->fly_seen ? s->fly_seen[unit + 1] : 0};
    const mech3d *m = tree->model = msim_debris_model(s, &(msim_debris){.actor = unit, .repr = repr});
    int root = -1;
    for (int i = 0; i < m->skel_count; i++) tree->child[i] = tree->part[i] = -1;
    for (int i = 0; i < m->skel_count; i++) {
        int parent = -1;
        for (int j = 0; j < m->skel_count; j++)
            if (i != j && m->skel_index[j] == m->skel_parent[i]) { parent = j; break; }
        if (parent >= 0) {
            tree->next[i] = tree->child[parent];
            tree->child[parent] = i;
        } else {
            tree->next[i] = root;
            root = i;
        }
        for (int j = 0; j < m->part_count; j++)
            if (m->parts[j].node == m->skel_index[i] && !m->parts[j].hidden && m->parts[j].objl && m->parts[j].group) {
                tree->part[i] = j;
                break;
            }
    }
    return root;
}

static void detach_tree_parts(const struct detach_tree *tree, int at, int siblings, int depth)
{
    if (at < 0 || !depth) return;
    detach_tree_parts(tree, tree->child[at], 1, depth - 1);
    if (siblings) detach_tree_parts(tree, tree->next[at], 1, depth - 1);
    const int i = tree->part[at];
    const mech3d *m = tree->model;
    if (i >= 0 && m->parts[i].model.object_count > 0 && !mech3d_fly_loc(m, i, tree->gone) &&
        tree->sim->debris_count < MSIM_MAX_DEBRIS)
        detach_part(tree->sim, &m->parts[i], 2, tree->unit, i, tree->repr, tree->now);
}

static void detach_location(const struct detach_tree *tree, int at, int location, int depth)
{
    for (; at >= 0 && depth > 0; at = tree->child[at], depth--) {
        detach_location(tree, tree->next[at], location, depth - 1);
        const int i = tree->part[at];
        if (i >= 0 && tree->model->parts[i].group == location) {
            detach_tree_parts(tree, at, 0, depth);
            return;
        }
    }
}

static void on_location_lost(void *context, const combat_unit *unit, int location)
{
    msim *s = context;
    const int owner = unit == &s->player_unit ? -1 : (int)(unit - s->units);
    if (!s->fly_seen || msim_wreck_scattered(s, owner)) return;
    struct detach_tree tree;
    const int root = init_detach_tree(&tree, s, owner);
    detach_location(&tree, root, location, MECH3D_MAX_NODES);
    s->fly_seen[owner + 1] |= 1u << location;
}

/* A unit running into a wreck (GBL MW2.EXE 0x1fef0, the move test of every mech-controller unit - classes 1 2 4 5 6 8,
 * the player too - in state 2 or 4, every frame, before the world test): 0x20320 walks the units; one other than itself,
 * not yet blown apart (physics +0x110 bit 0x100), whose centre (+0x50..+0x58) is nearer the mover's new centre than the
 * two contact radii (+0xec) - the octagonal (4 max + mid + min) / 4 of the axis offsets - is a contact, unless it is a
 * wreck (state +0xa4 == 4): then 0x20d60 blows it apart and the move goes on as if nothing were there. 0x20d60: every
 * node of the wreck's object tree (0x2b9c0 -> 0x2b880 with 999) with a collision entry flies off as a blown-off part does
 * (the 128-slot pool; a node with no OBJL location (+0x16 == 0), a DUMMY (0x70) or one finding the pool full only
 * leaves the list), +0x110 |= 0x100, and sound 0xb5 plays at the wreck. DOSBox MAROSCN1 (W_m9_*: the "palex" cheat killed
 * the Falcon Nova standing on the hover limousine's road; at 123-125 s the limousine reaches it, the wreck flies apart
 * and the limousine drives on). The mover's centre: a walker's feet + MGEO centre height, a GBL class 2 unit's y
 * itself (0x278ac) */
float msim_unit_centre_y(const msim *s, int k)
{
    if (k < 0) return s->player_unit.y + s->player_centre_h;
    if (s->fly_y && !isnan(s->fly_y[k])) return s->units[k].y;
    return s->units[k].y + (s->centre_h ? s->centre_h[k] : 550.0f);
}
int msim_wreck_scattered(const msim *s, int k)
{
    return s->scattered && s->scattered[k < 0 ? s->actor_count : k];
}

static void scatter_wreck(msim *s, int k, const mech3d *m)
{
    if (!s->scattered || msim_wreck_scattered(s, k)) return;
    struct detach_tree tree;
    const int root = init_detach_tree(&tree, s, k);
    s->scattered[k < 0 ? s->actor_count : k] = 1;
    detach_tree_parts(&tree, root, 1, MECH3D_MAX_NODES);
    if (s->on_sound) {
        float p3[3] = {(float)m->origin[0], msim_unit_centre_y(s, k), (float)m->origin[2]};
        s->on_sound(s->shot_user, 0xb5, p3);
    }
    if (s->log) {
        char line[128];
        if (k < 0) snprintf(line, sizeof line, "%6.1fs the player's wreck is blown apart", (double)s->now / 1000.0);
        else snprintf(line, sizeof line, "%6.1fs the wreck of %s (%s) is blown apart", (double)s->now / 1000.0, s->actors[k].name, s->actors[k].group);
        s->log(s->log_user, line);
    }
}
static void scatter_wrecks(msim *s)
{
    int m, k;
    if (!s->scattered) return;
    for (m = -1; m < s->actor_count; m++) {   /* the movers: the player and the mech-controller units up and running */
        float p[3], r1;
        if (m < 0) {
            if (s->player_unit.destroyed || s->player_unit.shutdown) continue;
            p[0] = s->player[0]; p[2] = s->player[2]; r1 = s->player_radius;
        } else {
            if (s->units[m].destroyed || s->units[m].shutdown || fixed_unit(&s->actors[m])) continue;
            if (unit_starting(s, m, s->now)) continue;   /* starting up (ASSUMED not state 2 yet) */
            p[0] = (float)s->actors[m].mech.origin[0]; p[2] = (float)s->actors[m].mech.origin[2];
            r1 = s->radius ? s->radius[m] : 450.0f;
        }
        p[1] = msim_unit_centre_y(s, m);
        for (k = 0; k < s->actor_count; k++) {
            float a[3], mx, mn, md, oct;
            if (k == m || s->scattered[k] || !s->units[k].destroyed || s->units[k].intact_out || fixed_unit(&s->actors[k])) continue;
            a[0] = fabsf((float)s->actors[k].mech.origin[0] - p[0]);
            a[1] = fabsf(msim_unit_centre_y(s, k) - p[1]);
            a[2] = fabsf((float)s->actors[k].mech.origin[2] - p[2]);
            mx = fmaxf(a[0], fmaxf(a[1], a[2])); mn = fminf(a[0], fminf(a[1], a[2])); md = a[0] + a[1] + a[2] - mx - mn;
            oct = (4.0f * mx + md + mn) * 0.25f;
            if (oct < r1 + (s->radius ? s->radius[k] : 450.0f)) scatter_wreck(s, k, &s->actors[k].mech);
        }
    }
}

static void debris_step(msim *s, int32_t ticks)
{
    const int32_t now = sim_ticks(s);
    const int32_t fall = debris_gravity(s) * ticks;
    msim_debris *bodies[DEBRIS_MOTION_SLOTS] = {0};
    int kept = 0;
    for (int i = 0; i < s->debris_count; i++) {
        const msim_debris *d = &s->debris[i];
        if (now > d->until || (now == d->until && d->kind < 2)) {
            continue;
        }
        if (kept != i) s->debris[kept] = *d;
        if (d->moving) bodies[d->motion_slot] = &s->debris[kept];
        kept++;
    }
    s->debris_count = kept;
    for (int slot = 0; slot < DEBRIS_MOTION_SLOTS; slot++) {
        msim_debris *d = bodies[slot];
        if (!d) continue;
        /* 0x2bcb0 tests the sphere's lower half with the new vertical
         * velocity. The rebound changes the horizontal move on this frame. */
        int32_t velocity[3], spin[3];
        for (int axis = 0; axis < 3; axis++) {
            velocity[axis] = (int32_t)lrintf(d->v[axis] * 65536.0f);
            spin[axis] = (int32_t)lrintf(d->spin[axis] * 65536.0f);
        }
        const int32_t old_vy = velocity[1];
        int32_t dy = (int32_t)(((int64_t)(old_vy + (-fall >> 1)) * ticks) >> 16);
        velocity[1] -= fall;
        int rest = 0;
        if (velocity[1] <= 0) {
            int32_t centre[3];
            debris_centre(d, centre);
            const int32_t bottom = centre[1] - (d->sphere[3] >> 1);
            const int32_t ground = (int32_t)lrintf(msim_ground(s, (float)centre[0], (float)centre[2], (float)bottom));
            if (bottom + dy <= ground) {
                rest = velocity[1] > -0x8ca8 || old_vy > 0;
                dy = ground - bottom;
                velocity[1] = -(velocity[1] >> 2);
                if (dos_roll(s, 2)) {
                    velocity[1] >>= 1;
                    velocity[0] = -(velocity[0] >> 1);
                    velocity[2] = -(velocity[2] >> 1);
                }
                for (int axis = 0; axis < 3; axis++) spin[axis] = -(spin[axis] >> 1);
            }
        }
        d->p[0] += (float)(((int64_t)velocity[0] * ticks + 32768) >> 16);
        d->p[1] += (float)dy;
        d->p[2] += (float)(((int64_t)velocity[2] * ticks + 32768) >> 16);
        debris_turn(d, spin, ticks);
        for (int axis = 0; axis < 3; axis++) {
            d->v[axis] = rest ? 0.0f : (float)velocity[axis] / 65536.0f;
            d->spin[axis] = rest ? 0.0f : (float)spin[axis] / 65536.0f;
        }
        if (rest) d->moving = 0;
    }
}

static void car_inc(msim *s, int off);
static int car_counted(const world_actor *ac);
/* GBL 0x285d5 and 0x28d60: one death blast at the unit's centre, then
 * one secondary roll on each controller update for ten seconds.
 * Turrets and doors start the timer at once (0x2f2b3 and 0x33c3c). */
static void wrecks(msim *s)
{
    const int32_t now = sim_ticks(s);
    if (!s->wreck_until) return;
    for (int i = -1; i < s->actor_count; i++) {
        const combat_unit *u = i < 0 ? &s->player_unit : &s->units[i];
        if (!u->destroyed || u->intact_out || (i >= 0 && !s->armed[i])) continue;
        int32_t *until = &s->wreck_until[i < 0 ? s->actor_count : i];
        if (*until && now >= *until) continue;
        float pos[3] = {i < 0 ? s->player[0] : (float)s->actors[i].mech.origin[0], msim_unit_centre_y(s, i),
                        i < 0 ? s->player[2] : (float)s->actors[i].mech.origin[2]};
        if (!*until) {
            if (i < 0 && s->on_player_down) s->on_player_down(s->shot_user);
            if (i < 0 || !fixed_unit(&s->actors[i])) effect(s, 0x0d, pos, 0);
            *until = now + 1820;
        }
        if (dos_roll(s, 100) >= 21) continue;
        pos[0] += (float)(dos_gauss(s) / 2);
        pos[2] += (float)(dos_gauss(s) / 2);
        if (dos_roll(s, 100) < 60) effect(s, 3, pos, 1);
        else spawn_debris(s, 4, pos);
    }
}

/* the world box of a part as placed now */
static int part_box(const mech3d_part *p, float mn[3], float mx[3])
{
    int v, j;
    for (j = 0; j < 3; j++) { mn[j] = 1e30f; mx[j] = -1e30f; }
    if (p->model.object_count < 1 || p->model.objects[0].vert_count < 1) return -1;
    for (v = 0; v < p->model.objects[0].vert_count; v++) {
        float q[3];
        part_vertex(p, &p->model.objects[0].verts[v], q);
        for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
    }
    return 0;
}
/* a thing's bounding sphere (its collision object's +0x34..+0x40, 0x10029890: the vertex box's centre, the farthest
 * vertex), as the target bracket draws it (0x10022ea0); 0 when gone */
int msim_thing_sphere(const msim *s, int b, float c[3], float *r)
{
    const mech3d_part *pp;
    float mn[3], mx[3], best = 0;
    int v;
    if (!thing_point(s, b, c)) return 0;
    pp = &s->world->parts[s->bld[b].intact];
    if (part_box(pp, mn, mx) != 0) return 0;
    for (v = 0; v < 3; v++) c[v] = (mn[v] + mx[v]) * 0.5f;
    for (v = 0; v < pp->model.objects[0].vert_count; v++) {
        float q[3], d;
        part_vertex(pp, &pp->model.objects[0].verts[v], q);
        d = (q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) + (q[2] - c[2]) * (q[2] - c[2]);
        if (d > best) best = d;
    }
    *r = sqrtf(best);
    return 1;
}

/* path tasks (world3d_paths): move the carried world parts; a carried structure's box follows it */
static void mov_refresh(msim *s);
static void paths_step(msim *s)
{
    int b;
    if (world3d_paths_step(s->paths, (mech3d *)s->world, sim_ticks(s)) > 0)
        s->world_dirty = s->world_rebuild = 1;   /* parts whose paths ended: back in the static mesh and collision */
    for (b = 0; b < s->bld_count; b++) {
        struct msim_building *g = &s->bld[b];
        if (g->hp > 0 && g->intact >= 0 && g->intact < s->world->part_count && s->world->parts[g->intact].moving)
            part_box(&s->world->parts[g->intact], g->mn, g->mx);
    }
    mov_refresh(s);
}

/* 0x100174f0(c, 0) -> 0x10016280 with the unit itself as the killer (+0x114 = its own id): the ordinary death (state 4,
 * the death sequence: wrecks), the destroyed counters (MW2CAR.CFG, as for a kill: units destroyed, a wingman lost),
 * no kill for the player */
static void self_destruct(msim *s, int i)
{
    combat_unit *u = &s->units[i];
    char line[128];
    if (u->destroyed) return;
    u->destroyed = 1;
    {   /* GBL 0x25680: 'Mechs (class 1) +0x1e / +0x20 / +0x22, other units +0x4a / +0x4c / +0x4e; the player's star
         * (unit +8 = the player's table) +0x34 */
        static const int KILLED[3] = {0x1e, 0x20, 0x22}, KILLED_V[3] = {0x4a, 0x4c, 0x4e};
        int side = s->actors[i].friendly ? 2 : s->actors[i].alliance == 2 ? 1 : 0;
        if (car_counted(&s->actors[i])) car_inc(s, s->actors[i].unit_class == 1 ? KILLED[side] : KILLED_V[side]);
        if (s->actors[i].table == 0) car_inc(s, 0x34);
        if (s->msg_seen) s->msg_seen[i] |= 4;
    }
    if (s->log) {
        snprintf(line, sizeof line, "%6.1fs %s (%s) self-destructs - DESTROYED", (double)s->now / 1000.0, s->actors[i].name, s->actors[i].group);
        s->log(s->log_user, line);
    }
}

/* The messages a unit's state change posts (0x10031870, message table 0x1024f140):
 *  - a death (0x10016280, run once per unit for any cause - weapons, area damage, collisions, ammo, heat, self-destruct,
 *    ejection - and whoever the killer, the player, a starmate or nobody): a unit of the enemy alliance (its group's +0,
 *    0x10019040 == 1) by its class (unit +0, jump table 0x100165d8): 1 mech -> 0x15 "Enemy mech destroyed" (voice 70),
 *    2 hovercraft / 4 tank -> 0x16 "Enemy vehicle destroyed" (71), 3 turret -> 0x19 "Enemy target destroyed" (73),
 *    5 aircraft / 8 dropship -> 0x17 "Enemy aircraft destroyed" (72), 6 / 7 (doors) nothing; and a starmate (its group
 *    led by the player, 0x10018f90) -> 0x10031810(6, its point): "Point n" "destroyed";
 *  - (an enemy unit restarting, the player up: 0x1a "Enemy power-up detected" (74) - GBL posts it with the restart's
 *    sound in 0x27b05 case 0, see unit_startup_sound) */
static void unit_messages(msim *s)
{
    int i;
    if (!s->msg_seen || !s->armed) return;
    for (i = 0; i < s->actor_count; i++) {
        const world_actor *ac = &s->actors[i];
        const combat_unit *u = &s->units[i];
        int enemy = (ac->friendly ? 0 : ac->alliance) == 1;
        if (!s->armed[i] || (s->msg_seen[i] & 1)) continue;
        if (u->destroyed && !(s->msg_seen[i] & 4)) {
            /* GBL 0x25680 counts EVERY death in MW2CAR.CFG (the player's kill only for a projectile of his: DAT_000afebc,
             * set around a projectile's hit, 0x49838) - deaths by a fall, a collision, heat or an effect that the hit path
             * did not count: destroyed 'Mechs +0x1e.., other units +0x4a.., the player's star +0x34 / +0x36 */
            static const int KILLED[3] = {0x1e, 0x20, 0x22}, KILLED_V[3] = {0x4a, 0x4c, 0x4e};
            int side = ac->friendly ? 2 : ac->alliance == 2 ? 1 : 0;
            if (car_counted(ac)) car_inc(s, ac->unit_class == 1 ? KILLED[side] : KILLED_V[side]);
            if (ac->table == 0) car_inc(s, u->ejected == 1 ? 0x36 : 0x34);
            s->msg_seen[i] |= 4;
        }
        if (u->destroyed) {
            static const char *const KILL[9] = {NULL, "Enemy mech destroyed", "Enemy vehicle destroyed", "Enemy target destroyed",
                                                "Enemy vehicle destroyed", "Enemy aircraft destroyed", NULL, NULL, "Enemy aircraft destroyed"};
            static const int KILL_VOICE[9] = {0, 70, 71, 73, 71, 72, 0, 0, 72};
            int c = ac->unit_class;
            s->msg_seen[i] |= 1;
            if (enemy && c >= 0 && c < 9 && KILL[c] && s->on_message) s->on_message(s->message_user, KILL[c], KILL_VOICE[c]);
            if (ac->friendly && ac->table == 0) msim_order_message(s, star_point(s, i), 6);   /* "Point n destroyed" */
            continue;
        }
    }
}

static void collision_lods(msim *s);
static float drive_servo(float cur, float tgt, float T, float ticks);
/* GBL 0x170a0 reevaluates mission nodes after the unit controllers. The next
 * controller pass sees the new state and may assign its objective. */
static void apply_node_updates(msim *s)
{
    if (!s->minds || !s->ai_ok || !s->seen_node) return;
    for (int i = 0; i < s->actor_count; i++) {
        const world_actor *ac = &s->actors[i];
        ai_mind *m = &s->minds[i];
        const int in_star = ac->friendly && ac->table == 0 && !s->player_unit.destroyed;
        const int cur = ac->table < s->logic.table_count ? s->logic.current[ac->table] : -1;
        if (in_star || cur == s->seen_node[i] || !s->armed[i] || s->units[i].destroyed ||
            (dummy_unit(s, i) && ac->unit_class != 3))
            continue;
        const uint32_t kind = cur >= 0 ? s->logic.tables[ac->table].nodes[cur].kind : 0;
        const int lock = cur >= 0 ? s->logic.tables[ac->table].nodes[cur].lock : 0;
        s->seen_node[i] = cur;
        m->lock_bits = lock == 1 ? 2 : lock == 2 ? 1 : 0;
        /* 0x23dc0 leaves the active assignment in place while a state is saved. */
        if (m->counter) continue;
        actor_leave_attack(s, i);
        m->tgt = -2;
        m->target = 0;
        m->node_tgt = 0;
        m->to_navref = 0;
        if (kind & (0x400 | 0x800 | 0x10)) {
            m->state = kind & 0x400 ? AI_REST : AI_SHUTDOWN;
            ai_power_down(s, i);
        } else {
            ai_wake(s, i);
            if (m->state == AI_FOLLOW || m->state == AI_PATROL) guard_drop(m);
            m->state = group_leader(s, ac->table) == ac ? AI_IDLE : AI_FOLLOW;
            if (m->state == AI_IDLE) m->throttle = 0;
        }
    }
}

int32_t msim_fixed_servo(int32_t value, int32_t target, int32_t interval, int32_t ticks)
{
    return dos_servo_step(value, target, interval, ticks);
}

float msim_angle_servo(float value, float target, int32_t interval, int32_t ticks)
{
    const int32_t next = msim_fixed_servo((int32_t)lrintf(value * 65536.0f),
                                       (int32_t)lrintf(target * 65536.0f), interval, ticks);
    return (float)next / 65536.0f;
}

/* GBL 0x26d05 advances the two drive servos toward their existing demands. */
void msim_drive_servos(float *throttle, float *speed, float throttle_demand,
                       int32_t speed_demand, int slow, int32_t ticks)
{
    const int32_t next_throttle = msim_fixed_servo((int32_t)lrintf(*throttle * 1024.0f),
                                                (int32_t)lrintf(throttle_demand * 1024.0f), 36, ticks);
    const int32_t next_speed = msim_fixed_servo((int32_t)lrintf(*speed * (65536.0f / 182.0f)),
                                             speed_demand, slow ? 91 : 36, ticks);
    *throttle = (float)next_throttle / 1024.0f;
    *speed = (float)next_speed * (182.0f / 65536.0f);
}

/* GBL 0x272fa moves with the average velocity and clips tiny components. */
static void dos_horizontal_step(int32_t ticks, const int32_t acceleration[2], int32_t velocity[2], int32_t move[2],
                                int keep_small)
{
    for (int axis = 0; axis < 2; axis++) {
        const int32_t change = acceleration[axis] * ticks;
        move[axis] = (int32_t)(((int64_t)(velocity[axis] + (change >> 1)) * ticks) >> 16);
        velocity[axis] += change;
        if (velocity[axis] > -4096 && velocity[axis] < 4096 && !(keep_small && acceleration[axis])) velocity[axis] = 0;
    }
}

/* GBL 0x26e4a accelerates along the previous heading. */
void msim_dos_horizontal_motion(int32_t heading, int32_t speed, int32_t ticks, int grounded, int keep_small,
                                int32_t velocity[2], int32_t move[2])
{
    const int32_t direction[2] = {dos_sin(heading) >> 13, dos_cos(heading) >> 13};
    const int32_t interval = ticks < 45 ? 45 : ticks;
    int32_t acceleration[2] = {0};
    if (speed > -32 && speed < 32) speed = 0;
    for (int axis = 0; grounded && axis < 2; axis++) {
        const int32_t target = (int32_t)(((int64_t)speed * direction[axis] + 32768) >> 16);
        acceleration[axis] = (target - velocity[axis]) / interval;
    }
    dos_horizontal_step(ticks, acceleration, velocity, move, keep_small);
}

/* GBL 0x28063 allows turning at zero drive speed for a mobile player. */
static int32_t ground_leg_demand(int32_t input, int32_t speed, int can_turn_in_place)
{
    int32_t speed_index = speed / 10000;
    if (!speed_index && !can_turn_in_place) return 0;
    if (speed_index > 80) speed_index = 80;
    return (int32_t)dos_r29((int64_t)(input / 1024) * 90 * dos_cos(speed_index * 65536));
}

/* GBL 0x2f050 steps these servos before the turret's AI controller. */
static void actor_aim_move(msim *s, int i, float ticks)
{
    world_actor *ac = &s->actors[i];
    ai_mind *m = &s->minds[i];
    const int turret = ac->unit_class == 3;
    const float limit = s->twist_limit ? s->twist_limit[i] : 90.0f;
    const float twist_time = turret ? 145.0f : 109.0f;
    const float pitch_time = turret ? 145.0f : 36.0f;
    float demand = m->twist_demand;
    if (limit < 360.0f) {
        if (demand > limit) demand = limit;
        if (demand < -limit) demand = -limit;
        m->twist = drive_servo(m->twist, demand, twist_time, ticks);
    } else m->twist = msim_twist_round(m->twist, demand, twist_time, ticks);
    m->pitch = drive_servo(m->pitch, m->pitch_demand, pitch_time, ticks);
    ac->mech.twist = m->twist;
    ac->mech.tilt = turret ? 0.0f : m->pitch * 0.5f;   /* GBL 0x27a50 applies half the aim pitch to the torso. */
    const int32_t range = s->aim && s->aim[i].ok ? s->aim[i].conv.value : 50000;
    ac->mech.gun_pitch = turret ? m->pitch : msim_arm_pitch(&ac->mech, m->pitch, range);
}

/* The object task (0x1af20) advances the keys before physics. Its
 * flags are consumed later by the controller at 0x27edd and 0x2835f. */
static int actor_gait(msim *s, int i, int32_t frame_ticks)
{
    world_actor *ac = &s->actors[i];
    const ai_mind *m = &s->minds[i];
    const combat_unit *unit = &s->units[i];
    if (!s->anim_pl || !ac->anim.key_count) return 0;
    if (!ac->have_anim && (m->drive_slow || ac->speed <= 0.0f)) return 0;

    anim_player *anim = &s->anim_pl[i];
    const int held = unit->jet_on || unit->y - unit->ground > (s->centre_h ? s->centre_h[i] : 550.0f);
    const float throttle = m->thr_servo;
    int gait;
    const int sequence = anim_walk_request(throttle, m->reverse, anim->cur, &gait);
    const int rate = ac->mech.anim_rate > 0 ? ac->mech.anim_rate : 70;
    if (held) anim_player_hold(anim);
    const int events = anim_player_step(&ac->anim, anim, sequence, gait, rate, (float)frame_ticks);
    ac->t = anim->t;
    const char *trace = getenv("MW2_ANIM_TRACE");
    if (trace && i == atoi(trace))
        fprintf(stderr, "anim %.2fs actor %d held %d vy %.2f fuel %.0f jet %d y %.0f ground %.0f throttle %.2f key %.2f (seq %d)\n",
                s->now / 1000.0, i, held, unit->vy, unit->jet_fuel, m->jet, unit->y, unit->ground, throttle, ac->t, anim->cur);
    return events;
}

/* GBL 0x26d00 keeps the airborne velocity of a destroyed unit. A
 * collision (0x274ec) or fast descent into the ground (0x27762) breaks
 * it apart at its old pose. A grounded wreck keeps that pose. */
int msim_wreck_move(msim *s, int k, mech3d *mech, float velocity[2], int32_t ticks)
{
    combat_unit *u = k < 0 ? &s->player_unit : &s->units[k];
    const int flyer = k >= 0 && s->fly_y && !isnan(s->fly_y[k]);
    u->jet_on = 0;
    u->landed_vy = 0.0f;
    if (ticks <= 0 || msim_wreck_scattered(s, k) ||
        (flyer ? !s->minds[k].flight_airborne : u->y <= u->ground)) return 0;

    int32_t fixed_velocity[2] = {(int32_t)lrintf(velocity[0] * (65536.0f / 182.0f)),
                                 (int32_t)lrintf(velocity[1] * (65536.0f / 182.0f))};
    int32_t move[2];
    msim_dos_horizontal_motion(0, 0, ticks, 0, 0, fixed_velocity, move);
    float vy;
    /* For a flyer, the separate contact flag above already checked standing. */
    const float dy = combat_jets_dy(flyer ? &(combat_unit){.y = 1.0f, .vy = u->vy} : u, 0, 0.0f, ticks, &vy);
    /* Class 2 uses its authored elevation as the centre height.
     * GBL 0x278b4 restores that elevation after checking the attempted move. */
    const float feet = flyer ? 0.0f : u->y;
    const float height = msim_unit_centre_y(s, k) - feet;
    const float radius = k < 0 ? s->player_radius : s->radius ? s->radius[k] : 450.0f;
    const float x = (float)mech->origin[0], z = (float)mech->origin[2];
    const float from[3] = {x, feet + height, z};
    const float to[3] = {x + (float)move[0], from[1] + dy, z + (float)move[1]};
    float normal[3], centre[3], reach, other_velocity[3];
    const float ground = msim_ground(s, to[0], to[2], to[1]);
    if (!u->intact_out &&
        (msim_unit_contact(s, k, from, to, normal, centre, &reach, other_velocity) != -2 ||
         !msim_can_move(s, x, z, to[0], to[2], feet, dy, height, radius) ||
         (feet + dy < ground && vy < -0x56276 / 65536.0f))) {
        scatter_wreck(s, k, mech);
        return 0;
    }

    mech->origin[0] += move[0];
    mech->origin[2] += move[1];
    for (int axis = 0; axis < 2; axis++)
        velocity[axis] = (float)fixed_velocity[axis] * (182.0f / 65536.0f);
    if (flyer) {
        s->minds[k].flight_airborne = dy > ground;
        u->vy = dy < ground ? 0.0f : vy;
        return 1;
    }
    u->ground = ground;
    u->y += dy;
    u->vy = vy;
    if (u->y < ground) combat_land(u, vy, &s->rng);
    return 1;
}

/* GBL 0x24b30 advances the unit poses before 0x51660 (projectiles).
 * All controllers run after these movement updates. */
static void actor_motion(msim *s, int32_t dt_ms, int32_t frame_ticks)
{
    const float dt = (float)dt_ms / 1000.0f;
    for (int i = 0; s->minds && s->ai_ok && i < s->actor_count; i++) {
        world_actor *ac = &s->actors[i];
        ai_mind *m = &s->minds[i];
        const int flyer = s->fly_y && !isnan(s->fly_y[i]);
        m->flight_contact = -2;
        if (s->armed[i] && s->units[i].destroyed && !fixed_unit(ac)) {
            const float h = ac->mech.heading * 3.14159265f / 180.0f;
            const float a = s->across ? s->across[i] : 0.0f;
            const float sh = sinf(h), ch = cosf(h);
            float velocity[2] = {sh * m->speed + ch * a, ch * m->speed - sh * a};
            if (msim_wreck_move(s, i, &ac->mech, velocity, frame_ticks)) {
                m->speed = sh * velocity[0] + ch * velocity[1];
                if (s->air_speed) s->air_speed[i] = m->speed;
                if (s->across) s->across[i] = ch * velocity[0] - sh * velocity[1];
                ac->mech.origin[1] = (int32_t)msim_draw_y(s, i);
                mech3d_pose(&ac->mech, ac->have_anim ? &ac->anim : NULL, ac->t);
            }
            if ((flyer ? !m->flight_airborne : s->units[i].y <= s->units[i].ground) || msim_wreck_scattered(s, i)) {
                m->speed = 0;
                if (s->air_speed) s->air_speed[i] = 0;
                if (s->across) s->across[i] = 0;
            }
        }
        if (!s->armed[i] || s->units[i].destroyed || (dummy_unit(s, i) && ac->unit_class != 3)) continue;
        m->gait_events = actor_gait(s, i, frame_ticks);
        actor_aim_move(s, i, (float)frame_ticks);
        {
            float rate, h, spd, top = ac->speed;
            /* the throttle -> speed chain (msim_drive_step: servos +0x44 / +0x24 and the velocity approach, 0x1001a180 /
             * 0x100190d0), the player's rule; reverse (input +0x2f, manoeuvres 8 / 10) only asks the gait code for the
             * reverse sequence (+0x88 = 2, 0x1000b3a0) and the drive turns x -0.5 once that sequence PLAYS (+0x84 == 2,
             * 0x1001a90a), as the player's (glview pl_move): from a run the stride goes run -> walk -> reverse first.
             * Class 4 units take the asked sequence at once (0x1000b3a0: object +0 == 4 -> +0x84 = +0x88); other
             * units without a walk animation never play one (+0x84 stays -1, 0x1000b5a0) - no reverse drive. The
             * throttle itself stays positive. AI mechs get no 12.5% turning creep (that is for object +0x10 != 2, the
             * player); 0x1001f910's 10% is set by ai.c */
            /* the moves: in contact with a mech or a wall in 1/30 s steps, the remainder carried, until MSIM_CONTACT_HOLD
             * steps in a row have touched nothing - the engine's contact responses are per frame and frame-rate dependent
             * (0x1000ba20, 0x1000b5e0), the port takes the 30 fps reference (as the player's, glview pl_locomote); out of
             * contact the frame is one move */
            float rest = dt, sdt;
            /* the frame's vertical move goes into the move test with the horizontal one (engine 0x10019310 -> 0x1000b5e0:
             * one 3D segment; walking it is 0): combat_jets makes it below unless a move was refused - then the 3D
             * impact's vertical move and reflected vertical velocity stand (dy_done, vy3) */
            /* the jets firing (input +0x1d, fuel c[0x30] > 0, state 2: 0x10019310): with the legs turning (input +0xc not 0)
             * or a directional jet held (+0x1e / +0x1f / +0x20 / +0x21) no lift - the vertical acceleration 0 (rising: -g),
             * 0x100196cc..0x10019711; else lift (combat_jets). The flag is combat_unit.jet_forward (combat_jets_dy /
             * combat_jets) */
            /* Movement (0x26d05) precedes the controller's startup transition
             * (0x285b7). The newly online unit can move on the next frame. */
            const int move_ready = !unit_starting(s, i, s->now - dt_ms) && unit_up(s, i, m);
            const int move_jet = move_ready && m->jet;
            const float move_turn = move_ready ? m->turn : 0.0f;
            const float move_throttle = move_ready ? m->throttle_demand : 0.0f;
            int firing = move_jet && s->units[i].jets > 0 && s->units[i].jet_fuel > 0 && !s->units[i].no_jump && !s->units[i].shutdown;
            int jdir = m->jet_side < 0 ? 1 : m->jet_side > 0 ? 2 : m->jet_forward ? 3 : m->jet_back ? 4 : 0;   /* the first of
                                                                                   * left, right, forward, back */
            if (!firing || move_turn != 0.0f) jdir = 0;
            s->units[i].jet_forward = firing && (move_turn != 0.0f || jdir);
            const float ch = msim_unit_centre_y(s, i) - s->units[i].y;
            const float prior_ground = s->units[i].ground;
            /* A spawn has no previous ground contact. Start falling on
             * its first pass when the authored position is above ground. */
            const int standing = s->boot_frame > 1 && s->units[i].y <= prior_ground && s->units[i].vy == 0.0f;
            float end_vy = 0.0f, dy_done = 0.0f, vy3 = 0.0f;
            const float dy_frame = fixed_unit(ac) || flyer ? 0.0f : combat_jets_dy(&s->units[i], move_jet, dt, frame_ticks, &end_vy);
            int imp3 = 0, land3 = 0;
            /* the move tests (mech contacts 0x20320, spheres 0x207c0, the collision list 0x1c760 - the terrain too) run only
             * with the controller up (+0xa4 == 2) or destroyed (4): GBL MW2.EXE 0x1fef0 returns 0 at once otherwise, the
             * contact count +0xa8 cleared, and 0x26d05 stands the unit on 0x1c370's ground. Not up: starting (states 0 /
             * 1, online_at), shut down by heat (3, 0x252b0) or powered down by a rest / hold node (0x22ef0 AI states 10 /
             * 11: +0xa4 |= 3) - the player's rule (glview pl_move_tests). Others still test against it (0x20320 does not
             * look at the other's state) */
            int tests = s->units[i].destroyed || move_ready;
            int cm = !flyer && s->contact_acc && s->contact_hold && s->contact_hold[i] > 0;
            if (cm) s->contact_acc[i] += dt;
            else if (s->contact_acc) s->contact_acc[i] = 0;
            for (;;) {
                int touched = 0;
                int tested_large_contact = 0;
                if (cm) {
                    if (s->contact_acc[i] < 1.0f / 30.0f - 1e-5f) break;
                    s->contact_acc[i] -= 1.0f / 30.0f;
                    sdt = 1.0f / 30.0f;
                } else sdt = rest;
                /* ONE velocity (engine 0x10019310, +0xf4 / +0xfc), kept here as m->speed along the heading and across[i]
                 * across it (+ right): on the ground with the jets not firing it approaches heading x c[0xb] (m->speed by
                 * msim_drive_step, across at 1/45 per tick to 0); airborne or with the jets firing it is HELD - the servos
                 * run, a turn does not swing it - and only the directional jets' thrust and drag act, on all of it (the
                 * player's rule, glview: "Jet terminal speed", "Airborne velocity held"). The port had restarted every
                 * grounded frame from the walking speed, so an AI unit's ground thrust never built up */
                float flight_dy = 0.0f, flight_vy = 0.0f, flight_centre = s->units[i].y;
                if (flyer) {
                    s->units[i].y = s->units[i].ground = s->fly_y[i];
                    const int32_t ticks = sdt == dt ? frame_ticks : (int32_t)lrintf(sdt * 182.0f);
                    /* 0x26d05 keeps vertical rebound in the physics state.
                     * 0x278ac resets only the placed model's elevation. */
                    flight_dy = combat_jets_dy(&s->units[i], 0, sdt, ticks, &flight_vy);
                    flight_centre = s->fly_y[i] + flight_dy;
                }
                int air = s->units[i].y > s->units[i].ground, freev = air || firing;
                float v0 = m->speed, a0 = s->across ? s->across[i] : 0.0f, hd0 = ac->mech.heading;
                const float steer_speed = m->spd_servo;
                int revp = ac->unit_class == 4 ? m->reverse : (s->anim_pl && ac->have_anim && s->anim_pl[i].cur == 2);
                /* GBL 0x26d05 advances the servos toward the previous controller's demand.
                 * The contact integrator still subdivides ground motion at its reference rate. */
                const int full_step = !cm && sdt == dt;
                if (flyer || full_step) {
                    msim_drive_servos(&m->thr_servo, &m->spd_servo, move_throttle,
                                      m->speed_demand, m->drive_slow, frame_ticks);
                } else {
                    msim_drive_step(&m->thr_servo, &m->spd_servo, &m->speed, move_throttle, revp ? -0.5f : 1.0f, top,
                                    !(s->units[i].shutdown || s->units[i].immobile), m->drive_slow, sdt * 182.0f);
                }
                if (freev) m->speed = v0;
                /* the leg turn demand c[0xe] (GBL 0x27b05, 0x280a2..0x2810a): walking, input +0xc / 1024 x 90 x cos(min(80, kv))
                 * deg/s with kv = c[0xb] (16.16 cm/tick) / 10000, whole (~km/h) - and 0 for a computer-run unit while kv is 0
                 * (under ~1 km/h: no turning on the spot; the player turns there unless immobile); 0 when airborne (object +0x80
                 * bit 4, set by the move 0x276fb with the feet more than the centre height +0xd0 over the ground) unless the
                 * jets are held (input +0x1d, a tank): then input / 1024 x 90 x 2 while fuel is left after the burn, else 0 */
                rate = msim_leg_demand(move_turn, steer_speed, 0, s->units[i].speed_gain,
                                       s->units[i].y - s->units[i].ground > (s->centre_h ? s->centre_h[i] : 550.0f), 0, 0);
                if (move_jet && s->units[i].jets > 0 && !s->units[i].no_jump && !s->units[i].shutdown && s->units[i].jet_fuel >= 0)
                    rate = s->units[i].jet_fuel - sdt * 182.0f > 0 ? move_turn / 1024.0f * 90.0f * 2.0f : 0.0f;   /* the jets held (a
                                   * tank, state 2): x2 (0x102473d4) while fuel is left after the burn, else no turn (0x1001a180) */
                /* the heading turns by the leg turn SERVO's value (0x278e1: object +0x60 += c[0xf] x ticks / 182), servo +0x34 easing
                 * c[0xf] toward the demand with T = chop(0.3 x 182) = 54 ticks (0x26ad1 -> 0x4a990; stepped by 0x4a9d0 at the top
                 * of the move): a turn builds up and runs out over ~0.3 s. The port had turned at the demand at once */
                if (flyer || full_step) {
                    const int32_t turn = msim_fixed_servo((int32_t)lrintf(m->leg_srv * 65536.0f), m->leg_demand, 54, frame_ticks);
                    const int32_t step = (int32_t)((int64_t)turn * frame_ticks / 182);
                    m->leg_srv = (float)turn / 65536.0f;
                    ac->mech.heading = wrap180(ac->mech.heading + (float)step / 65536.0f);
                } else {
                    m->leg_srv = drive_servo(m->leg_srv, rate, 54.0f, sdt * 182.0f);
                    ac->mech.heading = wrap180(ac->mech.heading + m->leg_srv * sdt);
                }
                if (freev && s->across && ac->mech.heading != hd0) {   /* held: the world vector stays as the heading turns */
                    float d = (ac->mech.heading - hd0) * 3.14159265f / 180.0f, cd = cosf(d), sd = sinf(d);
                    m->speed = v0 * cd + a0 * sd; s->across[i] = a0 * cd - v0 * sd;
                }
                s->units[i].throttle_frac = fabsf(m->thr_servo) > 1.0f ? 1.0f : fabsf(m->thr_servo);
                {   /* the directional jets (0x10019310 / DOS 0x26ba2): v += ticks x (T dir + drag(v)), the drag f = k S + B of
                     * the whole velocity at the start of the step (msim_jet_drag, S the DOS (4 max + min) >> 2 of its x / z):
                     * terminal L = 2.5 x the top speed; world components under 0.0625 cm/tick snap to 0 */
                    float dv = 0;
                    combat_jets_forward(&s->units[i], jdir != 0, sdt, &dv);
                    s->units[i].jet_forward = firing && (move_turn != 0.0f || jdir);   /* the no-lift flag (above) */
                    if (dv > 0) {
                        float hh = ac->mech.heading * 3.14159265f / 180.0f, sh = sinf(hh), ch = cosf(hh), ticks = sdt * 182.0f;
                        float ac0 = s->across ? s->across[i] : 0.0f;
                        float vx = (sh * m->speed + ch * ac0) / 182.0f, vz = (ch * m->speed - sh * ac0) / 182.0f;   /* cm/tick */
                        float dx = jdir == 3 ? sh : jdir == 4 ? -sh : jdir == 2 ? ch : -ch;
                        float dz = jdir == 3 ? ch : jdir == 4 ? -ch : jdir == 2 ? -sh : sh;
                        float ax = fabsf(vx), az = fabsf(vz), S = ax > az ? ax + az * 0.25f : az + ax * 0.25f, kq, B, nvx, nvz;
                        msim_jet_drag(s->units[i].jet_ddy, ac->speed, &kq, &B);
                        nvx = vx + dx * dv; nvz = vz + dz * dv;
                        if (S > 1e-7f && (kq != 0 || B != 0)) { float f = kq * S + B; nvx -= vx * f * ticks; nvz -= vz * f * ticks; }
                        if (fabsf(nvx) < 0.0625f) nvx = 0;
                        if (fabsf(nvz) < 0.0625f) nvz = 0;
                        m->speed = (sh * nvx + ch * nvz) * 182.0f;
                        if (s->across) s->across[i] = (ch * nvx - sh * nvz) * 182.0f;
                    }
                }
                spd = m->speed;
                if (s->air_speed) s->air_speed[i] = spd;
                h = ac->mech.heading * 3.14159265f / 180.0f;
                {
                    float acr = 0.0f, nx, nz;
                    if (s->across && s->across[i] != 0.0f) {   /* the velocity across the heading (a contact / impact, the side
                                                                 * jets): x (1 - ticks / 45) on the ground with the jets not
                                                                 * firing, held otherwise; zero under 0.0625 cm/tick (0x10019310,
                                                                 * 0x102473b4 / 0x102473d0), the move by the mean */
                        float kq = sdt * 182.0f / 45.0f, a1 = s->across[i];
                        if (!freev) s->across[i] *= kq < 1.0f ? 1.0f - kq : 0.0f;
                        acr = 0.5f * (a1 + s->across[i]);
                        if (fabsf(s->across[i]) < 0.0625f * 182.0f) s->across[i] = 0;
                    }
                    nx = (float)ac->mech.origin[0] + (sinf(h) * spd + cosf(h) * acr) * sdt;
                    nz = (float)ac->mech.origin[2] + (cosf(h) * spd - sinf(h) * acr) * sdt;
                    if ((flyer || full_step) && !firing) {
                        const double rad = (double)hd0 * (3.141592653589793 / 180.0);
                        const double old_sin = sin(rad), old_cos = cos(rad);
                        const double scale = 65536.0 / 182.0;
                        int32_t velocity[2] = {(int32_t)lround((old_sin * v0 + old_cos * a0) * scale),
                                               (int32_t)lround((old_cos * v0 - old_sin * a0) * scale)};
                        int32_t move[2];
                        msim_dos_horizontal_motion((int32_t)lrintf(hd0 * 65536.0f),
                                                 (int32_t)lrintf(m->spd_servo * (float)scale), frame_ticks,
                                                 flyer ? !m->flight_airborne : !freev, 0, velocity, move);
                        nx = (float)ac->mech.origin[0] + (float)move[0];
                        nz = (float)ac->mech.origin[2] + (float)move[1];
                        spd = m->speed = (float)((sinf(h) * velocity[0] + cosf(h) * velocity[1]) / scale);
                        if (s->across) s->across[i] = (float)((cosf(h) * velocity[0] - sinf(h) * velocity[1]) / scale);
                        if (s->air_speed) s->air_speed[i] = spd;
                    }
                    if (s->contact_frac) {   /* the sub-cm rest of the last contact projection */
                        nx += s->contact_frac[i][0]; nz += s->contact_frac[i][1];
                        s->contact_frac[i][0] = s->contact_frac[i][1] = 0;
                    }
                    {   /* mech-mech contact, in 3D (engine 0x1000b5e0 -> 0x1000ba20 spheres, 0x10019310): the unit touched, the
                         * normal from its centre to this one's, the relative speed. On top of it (normal y above 0.7071) with
                         * the feet within 10 m of the terrain: landed - no damage to either, the mover stood on the terrain at its
                         * projection onto the sphere and pushed out of the sphere by the next frame's move; else this one
                         * takes collision damage by the normal (0x1000c160 / 0x1000c1f0: legs from below, head from above x
                         * the tonnage ratio, else arm / torso) on every contact tick - only the mover: the other takes damage
                         * only from its own movement's contacts (0x10019d77) - and a clang once per contact (on_sound -1). Walking or airborne, the move's end is projected onto the r1 + r2 sphere and
                         * it bounces off along the normal at half the relative speed (0x1000ba20 +0xf4 = n x max(1, dv / 2)) -
                         * pressing on, it slides round the other (the port had pushed a walker back 60 cm at -30 % speed). */
                        float x0 = (float)ac->mech.origin[0], z0 = (float)ac->mech.origin[2], ticks = sdt * 182.0f;
                        float air = s->units[i].y > s->units[i].ground + 1.0f;
                        float vy = flyer ? flight_vy : air ? s->units[i].vy : 0.0f;
                        float p0[3] = {x0, s->units[i].y + ch, z0}, p1[3] = {nx, s->units[i].y + ch + (flyer ? flight_dy : vy * ticks), nz};
                        const float sh = sinf(h), chd = cosf(h);
                        const float side = s->across ? s->across[i] : 0.0f;
                        float n[3], c[3], rr = 0, ov[3];
                        float sv[3] = {(sh * spd + chd * side) / 182.0f, vy, (chd * spd - sh * side) / 182.0f};
                        if (flyer) memcpy(m->flight_attempt, sv, sizeof sv);
                        int hit = tests ? msim_unit_contact(s, i, p0, p1, n, c, &rr, ov) : -2, pushout = 0;
                        /* set down inside the sphere of the unit it landed on (bump_with < 0): this frame's move ends inside it
                         * whatever its direction - the engine's push-out (0x1000ba20 tests only that the end is inside) */
                        if (hit == -2 && tests && s->bump_with && s->bump_with[i] < 0 && msim_unit_inside(s, i, -s->bump_with[i] - 2, p1, n, c, &rr, ov)) {
                            hit = -s->bump_with[i] - 2; pushout = 1;
                        }
                        if (hit != -2) {
                            if (flyer) m->flight_contact = hit;
                            /* A refused retry doubles the first rebound. A large-unit
                             * retry can cross scenery, which cancels the projection. */
                            const int large = !pushout &&
                                (s->radius[i] >= DOS_LARGE_CONTACT_RADIUS ||
                                 (hit == -1 ? s->player_radius : s->radius[hit]) >= DOS_LARGE_CONTACT_RADIUS);
                            if (flyer && large) m->flight_attempt[2] = ov[2];   /* GBL 0x206e9; later contacts see the copied Z. */
                            float projected[3];
                            const float height = flyer ? s->fly_y[i] : ch;
                            const int refused = large ? msim_unit_contact_retry(s, i, p0, p1, c, rr, height, projected)
                                                      : msim_contact_retest(p1, c, rr, NULL);
                            const float vx2 = refused ? 2.0f : 1.0f;
                            tested_large_contact = large;
                            touched = 1;
                            /* the engine's speeds (0x1000ba20): it copies the other's z velocity over its own (+0x108) before
                             * 0x1000c160 takes the difference, so the damage speed is |(dvx, dvy)|; the bounce is half of
                             * |(dvx, dvy, the other's vz)|, at least 1 cm/tick */
                            float dvx = sv[0] - ov[0], dvy = sv[1] - ov[1], dv = oct_len(dvx, dvy, 0.0f);   /* GBL 0x20ae0: the DOS length */
                            float bs = large ? msim_contact_bounce_speed(sv, ov) : 0.5f * sqrtf(dvx * dvx + dvy * dvy + ov[2] * ov[2]);
                            float px = large ? projected[0] : c[0] + n[0] * rr;
                            float py = (large ? projected[1] : c[1] + n[1] * rr) - ch;
                            float pz = large ? projected[2] : c[2] + n[2] * rr;
                            float gnd = msim_ground(s, px, pz, py + ch);   /* 0x10010080 at the centre */
                            if (getenv("MW2_CONTACT_TRACE")) fprintf(stderr, "contact %.2fs actor %d -> %d n %.2f %.2f %.2f dv %.2f feet %.0f above %.0f air %d\n", s->now / 1000.0, i, hit, n[0], n[1], n[2], dv, py, py - gnd, (int)air);
                            if (!flyer && n[1] > 0.70710677f && py - gnd < 1000.0f && py - gnd > -10000.0f) {   /* landed on it (0x10019c4e) */
                                /* the engine: the position projected onto the sphere (0x1000ba20), the feet taken as 1 cm under
                                 * the terrain there (local_5c = -1) - so it stands on the terrain at that point, inside the
                                 * sphere - vy 0, the velocity n x max(1, dv / 2) across the ground, the contact count cleared;
                                 * the next frame's move pushes it out (above) */
                                if (bs < 1.0f) bs = 1.0f;
                                bs *= vx2;
                                ac->mech.origin[0] = (int32_t)lrintf(px); ac->mech.origin[2] = (int32_t)lrintf(pz);
                                s->units[i].ground = gnd;
                                s->units[i].y = s->units[i].ground; s->units[i].vy = 0;
                                if (s->air_speed) s->air_speed[i] = 0;
                                m->speed = spd = (n[0] * sh + n[2] * chd) * bs * 182.0f;
                                if (large && s->across) s->across[i] = (n[0] * chd - n[2] * sh) * bs * 182.0f;
                                if (s->bump_with) s->bump_with[i] = -(hit + 2);
                            } else {
                                if (s->collision_damage)   /* every contact tick, the mover only (0x10019d6a -> 0x1000c160) */
                                    combat_collision_unit(&s->units[i], dv, n, ac->mech.heading + m->twist, hit == -1 ? s->player_unit.tons : s->units[hit].tons, &s->rng);
                                if (s->bump_with && s->bump_with[i] != hit + 2) {
                                    if (s->on_sound && dv > 0.5f) { float p3[3] = {(x0 + c[0]) * 0.5f, s->units[i].y, (z0 + c[2]) * 0.5f}; s->on_sound(s->shot_user, -1, p3); }
                                    s->bump_with[i] = hit + 2;
                                }
                                {   /* bounced off / pushed out: to the sphere's surface, moving away along the normal (walking too) */
                                    if (bs < 1.0f) bs = 1.0f;
                                    bs *= vx2;
                                    float rp = air || pushout ? rr + 1.0f : rr;   /* walking: onto the sphere itself (0x1000ba20) */
                                    float gx = large ? px : c[0] + n[0] * rp;
                                    float gz = large ? pz : c[2] + n[2] * rp;
                                    ac->mech.origin[0] = (int32_t)lrintf(gx); ac->mech.origin[2] = (int32_t)lrintf(gz);
                                    if (s->contact_frac) { s->contact_frac[i][0] = gx - (float)ac->mech.origin[0]; s->contact_frac[i][1] = gz - (float)ac->mech.origin[2]; }
                                    /* the projection is in 3D (0x1000ba20): walking too the centre goes to the sphere's surface,
                                     * lifted by n.y x the penetration (or lowered: back on the ground), and the velocity n x
                                     * max(1, dv / 2) carries n.y up - a small hop when the other's centre is lower */
                                    s->units[i].y = large ? py : c[1] + n[1] * rp - ch;
                                    s->units[i].ground = msim_ground(s, gx, gz, s->units[i].y + ch);
                                    if (s->units[i].y < s->units[i].ground) s->units[i].y = s->units[i].ground;
                                    float bounce[3] = {n[0] * bs, n[1] * bs, n[2] * bs};
                                    if (flyer && large) {
                                        /* GBL 0x20742 rounds the components before 0x274ab doubles them. */
                                        const int64_t speed16 = lrintf(bs * (65536.0f / vx2));
                                        for (int axis = 0; axis < 3; axis++) {
                                            const int64_t normal16 = lrintf(n[axis] * 65536.0f);
                                            bounce[axis] = (float)((normal16 * speed16 + 32768) >> 16) * (vx2 / 65536.0f);
                                        }
                                    }
                                    s->units[i].vy = bounce[1];
                                    if (flyer) {
                                        flight_vy = s->units[i].vy;
                                        flight_centre = py + ch;
                                    }
                                    spd = (bounce[0] * sh + bounce[2] * chd) * 182.0f;   /* along the heading */
                                    if (s->air_speed) s->air_speed[i] = spd;
                                    if (s->across) s->across[i] = (bounce[0] * chd - bounce[2] * sh) * 182.0f;   /* and across it */
                                    m->speed = spd;   /* the one velocity (msim_step's drive) */
                                    if (s->units[i].y <= s->units[i].ground + 1.0f) s->units[i].vy = 0;   /* on the ground */
                                }
                            }
                            nx = (float)ac->mech.origin[0]; nz = (float)ac->mech.origin[2];
                        } else if (s->bump_with) s->bump_with[i] = 0;
                    }
                    const float move_y = flyer ? s->fly_y[i] : s->units[i].y + dy_done;
                    float dy_sub = flyer ? flight_dy : imp3 ? vy3 * sdt * 182.0f : dt > 0.0f ? dy_frame * sdt / dt : 0.0f;   /* this move's share */
                    if (!tests || tested_large_contact || msim_can_move(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], nx, nz, move_y, dy_sub, ch, s->radius[i])) {
                        /* airborne too, in 3D (0x10019310: every move) */
                        dy_done += dy_sub;
                        /* the contact count (controller +0xa4, 0x1000b5e0) clears on a free move; a unit that does not move
                         * keeps it (and counts on) */
                        if (!tests || (int32_t)lrintf(nx) != ac->mech.origin[0] || (int32_t)lrintf(nz) != ac->mech.origin[2]) s->units[i].blocked = 0;   /* not up: +0xa8 = 0 (0x1fef0) */
                        ac->mech.origin[0] = (int32_t)lrintf(nx);
                        ac->mech.origin[2] = (int32_t)lrintf(nz);
                    } else {   /* walked into the world (engine 0x10019310 -> 0x1000b5e0): the move cut back to the touching
                                * point and the velocity reflected and cut to a quarter (msim_world_impact) - so pressing on, the
                                * speed stays under the damage threshold; unless harmless (a climbable face, the feet in the
                                * ground window: 0x10019c4e), collision damage at the attempted speed on every contact frame
                                * (0x10019d84 -> 0x1000c3c0 / 0x1000c1f0) and the object walked into takes its share */
                        float hh3 = ac->mech.heading * 3.14159265f / 180.0f;
                        /* the impact speed: GBL 0x20ca0 takes the DOS length of the velocity (+0x104..+0x10c, world x / y / z) */
                        float dyi = dy_sub, vyi = flyer ? flight_vy : imp3 ? vy3 : end_vy;
                        float wn[3], bx = nx, bz = nz, sp3 = oct_len((sinf(hh3) * spd + cosf(hh3) * acr) / 182.0f, vyi,
                                                                     (cosf(hh3) * spd - sinf(hh3) * acr) / 182.0f);
                        float sacr = s->across ? s->across[i] : 0.0f;
                        int imp = msim_world_impact3(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], &bx, &bz, move_y, &dyi, ch, s->radius[i],
                                                     ac->mech.heading, &m->speed, &sacr, &vyi);
                        if (flyer) {
                            flight_centre = s->fly_y[i] + dyi;
                            flight_vy = vyi;
                        } else if (dy_sub != 0.0f || dyi != 0.0f || vyi != 0.0f) {
                            imp3 = 1; vy3 = vyi; land3 = imp & 2;
                        }
                        if (s->air_speed) s->air_speed[i] = m->speed;   /* one velocity (+0xf4..0xfc): the airborne momentum is the reflected one too */
                        dy_done += dyi;
                        if (s->across) s->across[i] = sacr;
                        wn[0] = g_block_n[0]; wn[1] = g_block_n[1]; wn[2] = g_block_n[2];   /* the hit's normal (the second try's when refused) */
                        ac->mech.origin[0] = (int32_t)lrintf(bx); ac->mech.origin[2] = (int32_t)lrintf(bz);
                        if (s->contact_frac) { s->contact_frac[i][0] = bx - (float)ac->mech.origin[0]; s->contact_frac[i][1] = bz - (float)ac->mech.origin[2]; }   /* a wall slide's sub-cm moves */
                        /* the contact the AI reads (+0xa4, 0x10020e00) counts whatever the Collision Damage setting: 0x1000b5e0
                         * adds one for every refused move (0x10010530 hit), a mech or a sphere in the way; a harmless one
                         * clears it */
                        s->units[i].blocked = !(imp & 2);
                        if (!(imp & 2)) {
                            if (s->collision_damage)   /* Combat Variables: a global switch in the engine */
                                combat_collision(&s->units[i], sp3, wn[1], atan2f(-wn[0], -wn[2]) * 57.29578f - (ac->mech.heading + m->twist), &s->rng);   /* off heading + twist (GBL 0x20bc7: object +0x60 + +0x6c) */
                            msim_impact_damage(s, i, sp3);
                        }
                    touched = 1;
                        if (getenv("MW2_BLOCK_TRACE") && atoi(getenv("MW2_BLOCK_TRACE")) == i)   /* TEST ONLY */
                            fprintf(stderr, "block %.2fs actor %d at %d,%d by %s n %.2f %.2f %.2f\n", s->now / 1000.0, i, ac->mech.origin[0], ac->mech.origin[2],
                                    g_block_what ? g_block_what : "terrain", wn[0], wn[1], wn[2]);
                    }
                }
                if (flyer) {
                    const float ground = msim_ground(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], flight_centre);
                    const float height = flight_centre - s->fly_y[i];
                    /* GBL 0x276db updates ground contact before 0x278b4 restores the authored elevation. */
                    m->flight_airborne = height > ground;
                    if (height < ground) flight_vy = 0.0f;
                    s->units[i].vy = flight_vy;
                }
                if (touched && s->contact_hold) s->contact_hold[i] = MSIM_CONTACT_HOLD;
                if (!cm) break;
                if (!touched && --s->contact_hold[i] <= 0) {   /* out of contact: the rest of the frame as one move */
                    cm = 0; rest = s->contact_acc[i]; s->contact_acc[i] = 0;
                    if (rest <= 1e-5f) break;
                }
            }
            if (fixed_unit(ac)) s->units[i].ground = s->units[i].y;   /* 0x100219e0: no translation, no gravity */
            else if (flyer) {   /* 0x278ac keeps class 2 models at their authored elevation. */
                s->units[i].y = s->units[i].ground = s->fly_y[i]; s->units[i].landed_vy = 0;
            } else {
                s->units[i].ground = msim_ground(s, (float)ac->mech.origin[0], (float)ac->mech.origin[2], s->units[i].y + (s->centre_h ? s->centre_h[i] : 550.0f));
                float y3 = s->units[i].y + dy_done;
                combat_jets_after_move(&s->units[i], move_jet, dt, frame_ticks, prior_ground, standing, &s->rng);
                if (imp3 && land3)   /* a harmless impact (a ground-like face, the feet in the window) lands it: 0x10019c4e sets
                                      * the feet's height over the ground to -1, so 0x10019e41 stands it on the ground with the
                                      * touch-down's sound and fall damage at the impact's vertical speed, vy 0 */
                    combat_land(&s->units[i], vy3, &s->rng);
                else if (imp3) {   /* refused in 3D: where the impact left it, with the reflected vertical velocity */
                    s->units[i].y = y3; s->units[i].vy = vy3; s->units[i].landed_vy = 0;
                    if (s->units[i].y <= s->units[i].ground) combat_land(&s->units[i], vy3, &s->rng);
                }
                if (s->units[i].landed_vy < -5.384f && !s->units[i].destroyed && s->on_sound) {   /* the touch-down (0x10019e28 ->
                                                                                                    * 0x1001c0a0): MECMTNSF 0xe6 up to 16.154 cm/tick, MECMTNHD 0xe5 faster, at the mech */
                    float p3[3] = {(float)ac->mech.origin[0], s->units[i].y, (float)ac->mech.origin[2]};
                    s->on_sound(s->shot_user, s->units[i].landed_vy >= -16.154f ? 0xe6 : 0xe5, p3);
                }
            }
            ac->mech.origin[1] = (int32_t)msim_draw_y(s, i);
        }
    }
}

void msim_step(msim *s, int32_t dt_ms)
{
    if (dt_ms <= 0) return;   /* a sub-millisecond frame: its time is carried to the next one (glview sim_ms) */
    if (s->world_rebuild && s->world) { s->world_rebuild = 0; msim_set_world(s, s->world); }
    mtbl_world w;
    float dt = (float)dt_ms / 1000.0f;
    int i;
    w.user = s; w.targets = cb_targets; w.finished = cb_finished; w.started = cb_started;
    if (s->boot_frame < 4) s->boot_frame++;
    s->now += dt_ms;
    const int32_t frame_ticks = sim_ticks(s) - s->shot_ticks;
    s->fx_frame_ticks = frame_ticks;
    s->fx_stepped = 0;
    if (s->boot_frame == 1) {
        s->player_online_at = startup_ready_at(s->now, 0x444u + dos_roll(s, 0x16cu));
        (void)dos_roll(s, 10);   /* GBL 0x4184d, the player's startup sound fallback. */
        if (s->on_sound) {
            const float pos[3] = {s->player[0], msim_unit_centre_y(s, -1), s->player[2]};
            s->on_sound(s->shot_user, 0xf7, pos);
        }
    }
    if (!s->minds || !s->ai_ok)
        for (i = 0; i < s->actor_count; i++)
            if (s->armed[i]) unit_first_start(s, i);
    if (s->player_vertical) {   /* tools without their own player physics: stand the player on the terrain */
        s->player_unit.ground = msim_ground(s, s->player[0], s->player[2], s->player_unit.y + s->player_centre_h);
        combat_jets(&s->player_unit, 0, dt, -1, &s->rng);
    }
    player_aim_scan(s);
    actor_motion(s, dt_ms, frame_ticks);
    for (i = 0; i < s->actor_count; i++) {
        world_actor *ac = &s->actors[i];
        if (s->armed[i] && s->units[i].destroyed) continue;
        ac->mech.pose_off = ac->have_anim && s->anim_pl && !getenv("MW2_NO_POSE_OFF") ? s->anim_pl[i].off : NULL;
        mech3d_pose(&ac->mech, ac->have_anim ? &ac->anim : NULL, ac->t);
    }
    collision_lods(s);   /* the representations the next step's hit tests meet */
    combat_step(s, s->now - dt_ms);
    if (s->player_torso_sound && s->on_sound) {
        const float pos[3] = {s->player[0], msim_unit_centre_y(s, -1), s->player[2]};
        s->on_sound(s->shot_user, 0x13c, pos);
    }
    s->player_torso_sound = 0;
    if (!s->minds || !s->ai_ok) for (i = 0; i < s->actor_count; i++)
        combat_actor_step(s, i, dt_ms, frame_ticks);
    scatter_wrecks(s);   /* units that ran into a wreck blow it apart */
    wrecks(s);
    unit_messages(s);   /* deaths so far: announced before the mission tables look at them (0x10016280 posts at once) */
    /* AI (src/ai.c): every unit runs its AIT programs; the group's mission order picks the
     * order program (mapping assumed: destroy -> DESTROY, reach -> RECON, leave -> LEAVE,
     * otherwise DEFEND), leader or follower version. */
    if (s->star_post && s->minds && s->engage && s->cmd) group_assign(s, 0, -1, s->star_post - 2);   /* the player leads: its tick */
    s->star_post = 0;
    for (i = 0; s->minds && s->ai_ok && i < s->actor_count; i++) {
        world_actor *ac = &s->actors[i];
        ai_mind *m = &s->minds[i];
        const float previous_throttle = m->throttle, previous_turn = m->turn;
        struct attack_avoid_ctx avoid_context = {s, i};
        ai_view v;
        int cur = ac->table < s->logic.table_count ? s->logic.current[ac->table] : -1, prog;
        world_actor *l = group_leader(s, ac->table);
        float dx, dz;
        int enemy_who = -1, in_star = ac->friendly && ac->table == 0 && !s->player_unit.destroyed;
        float enemy_cy = 0;   /* the target's object height (+0x54: a unit's centre, a point's own y) for the elevation */
        if (!s->armed[i] || s->units[i].destroyed || (dummy_unit(s, i) && ac->unit_class != 3)) continue;
        /* The leader assigns one unit per controller pass. The elapsed
         * tick count does not add passes, and a new node is applied below. */
        if (l == ac && m->event_cond == 7) {   /* the leader's tick: its posted sighting (0x10011c50 -> 0x10014ba0) */
            group_assign(s, ac->table, i, m->event_who);
            m->event_cond = 0;
        }
        if (l == ac && !in_star && s->seen_node && s->seen_node[i] == cur)
            node_assign(s, ac->table, i);
        /* order program: engine 0x10014520 / 0x10014700. order = lowest set bit of the node kind
         * + 1 (no node = 0x200); the per-class tables (identical for classes 1-8) give: */
        {
            static const int LEAD[15] = {AIP_DEFLT, AIP_LDESTROY, AIP_LDESTROY, AIP_LDEFEND, AIP_LRECON, AIP_DEFLT, AIP_LRECON,
                                         AIP_DEFLT, AIP_DEFLT, AIP_LRECON, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_LLEAVE};
            static const int FOLL[15] = {AIP_DEFLT, AIP_FDESTROY, AIP_FDESTROY, AIP_FDEFEND, AIP_FRECON, AIP_DEFLT, AIP_FRECON,
                                         AIP_DEFLT, AIP_DEFLT, AIP_FRECON, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_DEFLT, AIP_FLEAVE};
            uint32_t k = cur >= 0 ? s->logic.tables[ac->table].nodes[cur].kind : 0x200;
            int order = 0, b;
            for (b = 0; b < 16; b++) if (k & (1u << b)) { order = b + 1; break; }
            if (order > 14) order = 0;
            prog = !in_star && l == ac ? LEAD[order] : FOLL[order];
            if (prog == AIP_DEFLT) prog = -1;          /* DEFLT already in slot 0 */
        }
        if (m->progs[1] != prog) {
            m->progs[1] = prog;
            /* engine 0x10014520 on a node change: kind 0x400 -> rest (10), 0x800 -> shutdown (11); otherwise the leader
             * idles (0) and the members follow (5). The player's star stops there - its mates stay in formation on the
             * player (node targets are never assigned to it; the bug where JACK's mates walked off to en01Star at the
             * start). Other stars then get the node's targets one member a tick (0x10014ba0, node_assign). */
            if (in_star) { if (!(s->cmd && s->cmd[i]) && m->state != AI_REST && m->state != AI_SHUTDOWN) { m->state = AI_FOLLOW; m->target = 0; } }
        }
        /* the attacker reaction (0x10012520, at the start of every rule pass unless lock bit 1): a live unit of another
         * alliance attacking this one (state 3 with this one as its target - the player only while firing at an
         * alliance-1 target, 0x10011c50 -> 0x10014110) makes this one target it */
        if (s->ai_who && !(s->cmd && s->cmd[i]) && !(in_star ? cur >= 0 && s->logic.tables[ac->table].nodes[cur].lock == 2 : (m->lock_bits & 1))) {
            int self_al = ac->friendly ? 0 : ac->alliance, att = -2, q3;
            int pt = s->player_target;
            /* the player is attacking a unit (its record state 3 with that unit as goal) once it has HIT it (0x516b0 ->
             * 0x23970 with the projectile's owner) or run into an enemy (0x21a80: contact +0xa8 with an alliance-1 unit
             * +0x7c -> 0x23970) - not for firing at it while targeted: a near miss does not wake a unit (the 3D editions'
             * rule the port had used; GBL has none such). FindAttacker 0x22a90 takes another alliance only (0x2b620) */
            (void)pt;
            if (self_al != 0 && s->player_victim == i && !s->player_unit.destroyed) att = -1;
            for (q3 = 0; q3 < s->actor_count && att == -2; q3++) {
                int al = s->actors[q3].friendly ? 0 : s->actors[q3].alliance;
                if (q3 != i && s->armed[q3] && !s->units[q3].destroyed && s->ai_who[q3] == i && al != self_al) att = q3;
            }
            /* GBL MW2.EXE 0x21e40 (the rule pass's first step, 0x21b60): no reaction while heading for the assigned nav
             * (state 8 with +0x14a == +0x16a), and 0x224c0(me, attacker, -3) looks for a groupmate (0x24270, not gone /
             * destroyed / powered down: +0x14 & 0x16) already in state 2 / 3 on the attacker - with the group's node kind
             * not 4 (destroy, all on one). Such a mate carrying a node order (+0x14e & 0x40, set by 0x24570 / 0x23dc0 and
             * cleared by 0x22ef0 only in the player's star) keeps it and this one does NOT react: one unit per attacker
             * turns, the rest go on with the order (JESS: two Ravens answer the Phantom / Executioner, two shoot the HPG
             * uplink; the port had all four turn). The player's star (+0x40 cleared there) is left as it was: ASSUMED */
            if (att != -2 && m->state == AI_GODIRECT && m->to_navref) att = -2;
            /* 0x21eb8: a unit already attacking this attacker keeps its assignment and fire deadline. */
            if (att != -2 && (m->state == AI_TARGET || m->state == AI_ATTACK) &&
                m->tgt == att) att = -2;
            if (att != -2 && !in_star) {
                int q4, kind4 = cur >= 0 && s->logic.tables[ac->table].nodes[cur].kind == 4;
                for (q4 = 0; q4 < s->actor_count && !kind4; q4++) {
                    float a1, a2, a3, a4, a5;
                    int wq = -2;
                    if (q4 == i || s->actors[q4].table != ac->table || !s->armed[q4] || s->units[q4].destroyed || (s->powered_down && s->powered_down[q4])) continue;
                    if (s->minds[q4].state != AI_TARGET && s->minds[q4].state != AI_ATTACK) continue;
                    if (!pick_enemy(s, q4, &a1, &a2, &a3, &a4, &a5, &wq) || wq != att) continue;
                    att = -2;
                    break;
                }
            }
            if (att != -2) {
                /* 0x21e40 -> 0x235e0(me, 2, attacker, 1): pushed; the entry (0x22ef0 case 2) sets the next fire decision
                 * rand(10) x 0x12 ticks on */
                actor_leave_attack(s, i);
                ai_save_assignment(m);
                m->state = AI_TARGET; m->target = 1; m->tgt = att; m->node_tgt = 0;
                m->next_fire_tick = target_fire_deadline(s);
                ai_wake(s, i);
            }
        }
        memset(&v, 0, sizeof v);
        v.heading = ac->mech.heading;
        v.heat = s->units[i].heat;
        v.range_c = ac->ai_range[0]; v.range_a = ac->ai_range[1]; v.range_b = ac->ai_range[2];   /* GPS (engine 0x10012000) */
        v.skill = ac->ai_skill;
        v.twist_limit = s->twist_limit ? s->twist_limit[i] : 90.0f;
        v.self_x = (float)ac->mech.origin[0]; v.self_z = (float)ac->mech.origin[2];
        {
            float ex = 0, ez = 0, ey = 0, ef = 0, eh = 0;
            int who = -1;
            v.has_enemy = pick_enemy(s, i, &ex, &ez, &ey, &ef, &eh, &who);
            enemy_who = v.has_enemy ? who : -1;
            v.enemy_is_player = v.has_enemy && who == -1;
            /* GBL MW2.EXE 0x2eb60 (0x2ebc2..0x2ebe6): the rand(3) a non-player target needs is skipped when the target
             * code +0x14a has the player's unit index in its low byte (0xa5c98, the first unit of the player's star -
             * 0x4f530; every GBL scene lists the player's star first, so index 0: ASSUMED) - the codes are 0x100 | nav,
             * 0x200 | unit, 0x400 | thing, so a nav point or thing number 0 counts as the player: JESS's HPG uplink
             * (thing 0) is fired on three times as often as another thing (DOSBox ref/AI_jr_*: the dish hit from ~115 s,
             * gone by ~145 s) */
            v.no_fire_roll = v.has_enemy && who == -3 && m->node_tgt && (m->node_tgt & 0xffff) == 0 &&
                             ((m->node_tgt >> 16) == 1 || (m->node_tgt >> 16) == 4);
            m->targets_player = v.enemy_is_player;
            v.enemy_x = ex; v.enemy_z = ez; v.enemy_heading = ef; v.enemy_height = ey - s->units[i].ground;   /* against my own height above my ground */
            enemy_cy = v.has_enemy && who >= -1 ? msim_unit_centre_y(s, who) : ey;
        }
        /* manoeuvre 1's slot counters: the target's record +0x1a0..+0x1a7 (GBL 0x2e9f0 / 0x2c590) - every unit has its own;
         * the port had one set (the player's) for every target. The front case of the pick reads the attacker's OWN
         * counters (0x2e9f0: param_1 + 0x1a0, the others the target's) */
        v.flank_slots = !v.has_enemy ? NULL : enemy_who == -1 ? s->flank_slots : enemy_who >= 0 && s->unit_flank ? s->unit_flank[enemy_who] : NULL;
        v.own_flank = s->unit_flank ? s->unit_flank[i] : NULL;
        if (s->provoked && s->provoked[i] > 0) {   /* MW2_PROVOKE=1 only (a port option, off by default) */
            ai_mind *pm = &s->minds[i];
            v.provoked = 1; s->provoked[i] -= dt;
            /* turn on the attacker: the engine's provoked mechs take the attacker as their target and attack (0x10014110
             * marks the attacker attacking; 0x10012de0 picks it) - whatever their program was doing */
            if (pm->state != AI_TARGET && pm->state != AI_ATTACK) { pm->prev_state = pm->state; pm->state = AI_ATTACK; pm->target = 1; }
        }
        {   /* condition references and the manoeuvre tests (see ai.h) */
            int c7 = c7_pick(s, i, &v.c7_nearest);
            v.c7_ok = c7 != -2;
            m->post_who = c7;
            v.commanded = (s->cmd && s->cmd[i] != 0) || m->lock_bits;
            v.unit_led = !in_star;
            if (m->nav_ok) {
                float nx = m->nav_x - (float)ac->mech.origin[0], nz = m->nav_z - (float)ac->mech.origin[2];
                v.navref_ok = 1; v.navref_radius = 3000.0f;
                v.navref_dist = sqrtf(nx * nx + nz * nz); v.navref_bearing = atan2f(nx, nz) * 180.0f / 3.14159265f;
            }
            if (l && l != ac) {
                float lx = (float)l->mech.origin[0] - (float)ac->mech.origin[0], lz = (float)l->mech.origin[2] - (float)ac->mech.origin[2];
                v.leader_ok = 1; v.leader_dist = sqrtf(lx * lx + lz * lz);
            } else if (in_star) {
                float lx = s->player[0] - (float)ac->mech.origin[0], lz = s->player[2] - (float)ac->mech.origin[2];
                v.leader_ok = 1; v.leader_dist = sqrtf(lx * lx + lz * lz);
            }
            v.contact = (s->bump_with && s->bump_with[i] > 0) || s->units[i].blocked;   /* controller +0xa4 (cleared on landing on a unit) */
            v.contact_unit = s->bump_with && s->bump_with[i] > 0;
            v.out_of_weapons = combat_out_of_weapons(&s->units[i]);                  /* 0x10020880 */
            v.moving = ac->speed > 0 && !fixed_unit(ac);   /* controller +0x88: the top speed (0x10041410; 0 for turrets, 0x100219c9) */
        }
        v.can_jump = s->units[i].jets > 0 && !s->units[i].no_jump && s->units[i].jet_fuel >= 6.0f;
        v.avoiding = s->avoid_side && s->avoid_side[i] != 0;
        v.attack_avoid = attack_avoid_obstacles;
        v.avoid_context = &avoid_context;
        v.jet_fuel = s->units[i].jet_fuel;
        v.height = s->units[i].y - s->units[i].ground;   /* above the terrain (ai.h): y is absolute - on raised ground the
                                                          * jump manoeuvres never saw a landing */
        /* the jump pre-check's probes (GBL 0x2cb80 -> 0x2dd50 / 0x2e450), only when the rest of it holds: the target a unit,
         * the line to it from the unit's own height blocked and from the target's height clear */
        v.target_not_unit = v.has_enemy && enemy_who < -1;
        if (!v.target_not_unit && v.has_enemy && m->state == AI_ATTACK && (v.can_jump || m->man == 9) && v.enemy_height > v.height + 800.0f) {
            float to[3] = {v.enemy_x, msim_unit_centre_y(s, enemy_who), v.enemy_z};
            v.los_blocked_low = !jump_line_clear(s, i, enemy_who, msim_unit_centre_y(s, i), to);   /* 0x2dd50 */
            v.jump_blocked = v.los_blocked_low && jump_line_clear(s, i, enemy_who, to[1], to) ? 0 : 1;
        }
        v.pilot_level = ac->ai_level > 0 ? ac->ai_level : 1;   /* GBL 0x218ae defaults only zero. */
        v.weapon_range = combat_max_range(&s->units[i]);
        v.is_leader = !in_star && l == ac;
        enemy_geometry(&v, enemy_cy - msim_unit_centre_y(s, i));
        {   /* the player's star (engine: the player leads it; "my leader" 0x2201 = the player) and its orders */
            int star = ac->friendly && ac->table == 0 && !s->player_unit.destroyed;
            int c = s->cmd ? s->cmd[i] : 0, t = s->cmd_target ? s->cmd_target[i] : -1;
            if (star && s->mate_target) {
                /* condition 6 (0x10013090): the mate's target is destroyed -> "Point N reports target destroyed"
                 * (message 5) for units the player leads. A commanded attacker then leaves its state through the
                 * exit hook 0x10013680: message 10 ("task complete") only if it was still closing (state 2), and
                 * either way it goes back to the formation (action 3 pop / the rule's state 5) - still commanded
                 * (+0x152 & 3 is never cleared there), so it picks no targets of its own until Engage at Will. */
                int mt = s->mate_target[i];
                if ((mt >= 0 || MSIM_IS_THING(mt)) && !command_target_live(s, mt)) {
                    msim_order_message(s, star_point(s, i), 5);
                    if (c == MSIM_CMD_ATTACK && mt == t) {
                        if (m->state == AI_TARGET) msim_order_message(s, star_point(s, i), 10);
                        s->cmd[i] = c = MSIM_CMD_JOIN; s->cmd_target[i] = t = -1;
                        m->state = AI_FOLLOW; m->target = 0;
                    } else if (!c && (m->state == AI_TARGET || m->state == AI_ATTACK)) { m->state = AI_FOLLOW; m->target = 0; }
                    s->mate_target[i] = -1;
                }
                if (c == MSIM_CMD_ATTACK && !command_target_live(s, t)) {   /* destroyed by someone else */
                    if (m->state == AI_TARGET) msim_order_message(s, star_point(s, i), 10);
                    s->cmd[i] = c = MSIM_CMD_JOIN; s->cmd_target[i] = t = -1;
                    m->state = AI_FOLLOW; m->target = 0;
                }
                if (c == MSIM_CMD_DEFEND && !command_target_live(s, t) && s->defend_leg &&
                    s->defend_leg[i] < 4) {
                    /* the defended mech died before the first patrol point was reached: message 10 (exit hook, state 7,
                     * target flag 4) and back to the formation; after that the mate keeps patrolling the wreck */
                    msim_order_message(s, star_point(s, i), 10);
                    s->cmd[i] = c = MSIM_CMD_JOIN; s->cmd_target[i] = t = -1;
                    m->state = AI_FOLLOW; m->target = 0;
                }
            }
            if (star && c) {
                /* a commanded mate keeps its task: the target choice is off (condition 7, 0x10012fd0, returns 0 while +0x152 & 3) */
                if (c == MSIM_CMD_ATTACK) {
                    if (v.has_enemy && m->state != AI_TARGET && m->state != AI_ATTACK) { m->state = AI_TARGET; m->target = 1; }
                } else v.has_enemy = 0;
            }
            if (star && (c == MSIM_CMD_DEFEND || c == MSIM_CMD_DISENGAGE)) {
                float tx = 0, tz = 0, r = 10000.0f;
                int ok = 0;
                if (c == MSIM_CMD_DEFEND && s->defend_leg) {
                    /* engine 0x10013f00: four 30 m patrol points at x - R, z - R, x + R, z + R round the defended mech, R
                     * = its reference range (0x10013450: a unit 100 m); the goal is the first own point in the nav table;
                     * DEFLT state 7 re-enters on reaching it (cond 3, ref 0x2a; ref2 0x40 = the mech), every other point
                     * deleted and four more made round the mech's new position (guard_drop / guard_enter). No engagement:
                     * condition 7 is blocked while commanded and the group assignment skips commanded units */
                    if (m->guard_n == 0 && m->state == AI_PATROL) guard_enter(s, m, command_target_code(t));
                    if (m->guard_n > 0) { tx = m->guard[0][0]; tz = m->guard[0][1]; r = 3000.0f; ok = 1; }
                }
                if (c == MSIM_CMD_DISENGAGE && s->player_nav >= 0 && s->player_nav < s->nav_count) {
                    tx = (float)s->navs[s->player_nav].x; tz = (float)s->navs[s->player_nav].z; r = (float)s->navs[s->player_nav].radius; ok = 1;
                }
                if (ok) {
                    dx = tx - (float)ac->mech.origin[0]; dz = tz - (float)ac->mech.origin[2];
                    v.has_goal = 1; v.goal_radius = r;
                    v.goal_dist = sqrtf(dx * dx + dz * dz); v.goal_bearing = atan2f(dx, dz) * 180.0f / 3.14159265f;
                }
            } else if (star && c != MSIM_CMD_ATTACK && c != MSIM_CMD_SHUTDOWN) {
                /* follow the player: the formation slot relative to the player's facing */
                float h = s->player_facing * 3.14159265f / 180.0f;
                float sx = s->player[0] + cosf(h) * ac->form_x + sinf(h) * ac->form_z;
                float sz = s->player[2] - sinf(h) * ac->form_x + cosf(h) * ac->form_z;
                dx = sx - (float)ac->mech.origin[0]; dz = sz - (float)ac->mech.origin[2];
                v.has_goal = 1; v.goal_radius = 3000.0f;   /* formation slots are 30 m nav points (0x1001cab0) */
                v.goal_dist = sqrtf(dx * dx + dz * dz); v.goal_bearing = atan2f(dx, dz) * 180.0f / 3.14159265f;
                if (m->state == AI_IDLE || m->state == AI_PATROL) m->state = AI_FOLLOW;
                l = NULL;                                  /* the leader is the player, not an actor */
            }
            if (star) goto star_done;
        }
        if (!ac->leader && l && l != ac) {
            /* follower: its formation slot behind the leader */
            float h = l->mech.heading * 3.14159265f / 180.0f;
            float sx = (float)l->mech.origin[0] + cosf(h) * ac->form_x + sinf(h) * ac->form_z;
            float sz = (float)l->mech.origin[2] - sinf(h) * ac->form_x + cosf(h) * ac->form_z;
            dx = sx - (float)ac->mech.origin[0]; dz = sz - (float)ac->mech.origin[2];
            v.has_goal = 1; v.goal_radius = 3000.0f;   /* formation slots are 30 m nav points (0x1001cab0) */
            v.goal_dist = sqrtf(dx * dx + dz * dz); v.goal_bearing = atan2f(dx, dz) * 180.0f / 3.14159265f;
            if (m->state == AI_IDLE || (m->state == AI_PATROL && !m->node_tgt)) m->state = AI_FOLLOW;   /* (a node's guard: kept) */
        } else if (cur >= 0) {
            const mtbl_node *n = &s->logic.tables[ac->table].nodes[cur];
            float tx, tz, r;
            if (msim_is_player_rec(s, n->target) && !s->player_unit.destroyed) {
                /* attack order: the goal is the player */
                v.has_goal = 1; v.goal_radius = 10000.0f; v.goal_dist = v.enemy_dist; v.goal_bearing = v.enemy_bearing;
            } else if (target_pos(s, n->target, &tx, &tz, &r) == 0) {
                dx = tx - (float)ac->mech.origin[0]; dz = tz - (float)ac->mech.origin[2];
                v.has_goal = 1; v.goal_radius = r;
                v.goal_dist = sqrtf(dx * dx + dz * dz); v.goal_bearing = atan2f(dx, dz) * 180.0f / 3.14159265f;
            }
        }
        if (m->node_tgt && (m->state == AI_PATROL || (m->state == AI_GODIRECT && !m->to_navref && !m->target))) {
            /* a node task's goal +0x14c (0x10014ba0): patrol (kind 4) heads for its first own 30 m point (0x10013f00), go to
             * (0x100) for the target itself within 0x10013450's range (a nav point's radius, else 100 m) - the movement of
             * states 6-8 (0x100130f0: throttle 0x100134c0 by that range, steering 0x10013600) */
            float p[3], r = 3000.0f;
            int ok = 0;
            if (m->state == AI_PATROL && m->guard_n > 0) { p[0] = m->guard[0][0]; p[2] = m->guard[0][1]; ok = 1; }
            else if (m->state == AI_GODIRECT) ok = task_pos(s, m->node_tgt, p, &r);
            if (ok) {
                dx = p[0] - (float)ac->mech.origin[0]; dz = p[2] - (float)ac->mech.origin[2];
                v.has_goal = 1; v.goal_radius = r;
                v.goal_dist = sqrtf(dx * dx + dz * dz); v.goal_bearing = atan2f(dx, dz) * 180.0f / 3.14159265f;
            }
        }
    star_done:
        v.speed_kmh = fabsf(m->speed) * 0.036f;   /* actual speed */
        {
            /* GBL MW2.EXE 0x21a80: the rule pass 0x21b60 runs for every computer-run unit (+0x10 == 2) in every AI state but
             * 12 - resting (10) and shut down (11) included (DEFLT's state 10 rule: condition 7 within the GPS range a ->
             * post the sighting to the leader, whose assignment 0x24310 sends the unit at it). Any state entered then goes
             * through 0x22ef0, which restarts a powered-down unit's controller (+0x14 & 0x10 -> +0xa4 = 0: the start-up
             * again) unless the state entered is 10 / 11 itself (+0xa4 |= 3). The port had run no rules while powered down:
             * BRANSCN1's turrets, held at the start, never woke on the player standing under them until their hold ended
             * (DOSBox: they fire from ~8 s and kill the start-up player within seconds; the port's first shot came at
             * 14 s) */
            int was_down = s->powered_down && s->powered_down[i];
            m->roll = dos_roll;
            m->roll_context = s;
            /* On the first DOS controller pass the NPCs are still in
             * shutdown, before the initial node changes reach them. */
            if (s->boot_frame > 1) ai_step(&s->ai, m, &v, frame_ticks, sim_ticks(s));
            m->roll = NULL;
            m->roll_context = NULL;
            if (m->entered && was_down && m->state != AI_REST && m->state != AI_SHUTDOWN) ai_wake(s, i);
            else if (m->entered && !was_down && (m->state == AI_REST || m->state == AI_SHUTDOWN)) ai_power_down(s, i);   /* a pop back to 10 / 11 */
            if (s->powered_down && s->powered_down[i]) { m->throttle = 0; m->turn = 0; m->wants_fire = 0; }
            if (m->entered) {   /* 0x10013e00: the exit (0x10013680 cases 5 / 7 -> 0x10013e90) and the entry (0x10013790 case 7
                                 * -> 0x10013f00 round the target +0x14e: a node's guard target, a Defend order's mech) */
                int c = s->cmd ? s->cmd[i] : 0, t = s->cmd_target ? s->cmd_target[i] : -1;
                if (m->entered_from == AI_FOLLOW || m->entered_from == AI_PATROL) guard_drop(m);
                if (m->state == AI_PATROL) {
                    if (in_star && c == MSIM_CMD_DEFEND) {
                        if (m->entered_from == AI_PATROL && s->defend_leg) s->defend_leg[i] |= 4;   /* a patrol point reached */
                        guard_enter(s, m, command_target_code(t));
                    }
                    else if (!in_star && m->node_tgt) guard_enter(s, m, m->node_tgt);
                }
            }
        }
        if (getenv("MW2_TEST_HOLD_ACTOR") && atoi(getenv("MW2_TEST_HOLD_ACTOR")) == i) {   /* TEST hook: this unit stands still
                                                                                               * (no walking, turning, jets, dodges or fire) */
            m->throttle = 0; m->turn = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0; m->jet_side = 0; m->wants_fire = 0; m->reverse = 0;
        }
        if (m->self_destruct) {
            /* input +0x43 (manoeuvre 6's charge ended within 20 m, 0x1001fb90): the DOS game (0x27785 -> 0x265f0; its
             * charge 0x2d4a0) destroys it at once (the 3D editions waited 0x16a ticks in state 7). No message or sound for
             * an AI unit (message 4 is the player's) */
            if (s->log) {
                char line[128];
                snprintf(line, sizeof line, "%6.1fs %s (%s) self-destruct (input +0x43)", (double)s->now / 1000.0, ac->name, ac->group);
                s->log(s->log_user, line);
            }
            m->self_destruct = 0; self_destruct(s, i);
        }
        if (s->ai_who) s->ai_who[i] = m->state == AI_ATTACK && v.has_enemy ? enemy_who : -2;
        if (s->cmd && s->cmd[i] == MSIM_CMD_SHUTDOWN) { m->state = AI_SHUTDOWN; m->throttle = 0; m->turn = 0; m->wants_fire = 0; m->target = 0; }
        /* action 4 (0x100141e0 -> 0x10014270): (condition, the pick) to the leader - itself when it leads - if it has none
         * pending; the player's star posts to the player (its assignment runs at the top of the next step) */
        if (m->post_cond && in_star) { if (!s->star_post) s->star_post = m->post_who + 2; }
        else if (m->post_cond) {
            ai_mind *lm = l ? &s->minds[l - s->actors] : m;
            if (lm->event_cond == 0) { lm->event_cond = m->post_cond; lm->event_who = m->post_who; }
        }
        if (m->c7_fired && (m->state == AI_TARGET || m->state == AI_ATTACK)) m->tgt = m->post_who;   /* ref2 0x25: the pick */
        if (m->state != AI_TARGET && m->state != AI_ATTACK && !(m->state == AI_GODIRECT && m->target)) m->tgt = -2;
        if (in_star && s->mate_target && (m->state == AI_TARGET || m->state == AI_ATTACK))
            s->mate_target[i] = s->cmd && s->cmd[i] == MSIM_CMD_ATTACK ? s->cmd_target[i] : enemy_who;
        m->post_cond = 0;
        combat_actor_step(s, i, dt_ms, frame_ticks);
        if ((m->gait_events & ANIM_EV_STEP) && s->on_sound && !s->units[i].destroyed) {
            const float pos[3] = {(float)ac->mech.origin[0], msim_unit_centre_y(s, i), (float)ac->mech.origin[2]};
            s->on_sound(s->shot_user, 0x103, pos);
        }
        if (m->gait_events & ANIM_EV_SLOW) m->drive_slow = 1;
        unit_first_start(s, i);
        /* every class but turrets and doors drives with the mech controller (0x1001a180 / 0x10019310): vehicles too, at
         * their MEK speed (they have no walk animation; the old !have_anim test kept every tank, hovercraft and gunship
         * at its spawn point) */
        if (s->units[i].shutdown || s->units[i].immobile || fixed_unit(ac)) m->throttle = 0;
        if (fixed_unit(ac)) { m->turn = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0; m->jet_side = 0; }
        /* the controller not up (GBL 0x27b05: +0xa4 != 2 - starting, states 0 / 1; shut down by heat or a key, 3; powered
         * down by a rest / hold node or the shutdown order, AI states 10 / 11 -> +0xa4 |= 3 in 0x22ef0): the AI still
         * thinks (0x21a80 runs first, every state), but at 0x2840d the drive is zeroed - throttle demand +0x48 = 0x400
         * (none), leg turn +0x38, torso twist demand +0x08 and pitch demand +0x18 = 0, input +8 and the jets / fire flags
         * cleared - and the fire step 0x53200 runs only in state 2. The servos (0x4a9d0 in 0x26d05, every state) ease the
         * torso back to the centre */
        {   /* the fall brake (GBL MW2.EXE 0x2ddc0, called by the state handler 0x22800 for AI states 1, 2, 4-10 and by the
             * attack manoeuvres 0, 1, 2, 3, 7, 8 and 12 in 0x2c590, when no rule fired): a unit with jets (controller
             * +0xc4 >= 0, +0xf0 != 0) whose centre (object +0x54) is under y 20000 sets the jet input +0x1d while it falls
             * faster than -899859.3 / 65536 = 13.73 cm/tick (double 0xa0af8) and clears it once slower than 0xc1d89 =
             * 12.12 cm/tick; in between it keeps it. So a Raven walking off JESS's 207 m ridge lands under the fall damage
             * speed 0x102762 (16.15 cm/tick, 0x26d05) instead of free-falling (DOSBox ref/AI_jr_*) */
            int st = m->state, mn = m->man, handled = (st >= 1 && st <= 10 && st != AI_ATTACK) ||
                (st == AI_ATTACK && m->man_ticks > 0.0f && (mn == 0 || mn == 1 || mn == 2 || mn == 3 || mn == 7 || mn == 8 || mn == 12));
            if (!handled || m->rule_fired || s->units[i].jets <= 0 || s->units[i].jet_fuel < 0 || s->units[i].no_jump) m->fall_jet = m->fall_jet && handled;
            else if (msim_unit_centre_y(s, i) < 20000.0f) {
                if (s->units[i].vy < -899859.3f / 65536.0f) m->fall_jet = 1;
                else if (s->units[i].vy > -(float)0xc1d89 / 65536.0f) m->fall_jet = 0;
            }
            if (m->fall_jet) m->jet = 1;
        }
        if (s->units[i].offline || !unit_up(s, i, m)) {
            /* 0x28436 clears the leg servo demand and keeps the AI's raw turn input. */
            m->throttle = 0; m->wants_fire = 0; m->jet = 0; m->jet_forward = 0; m->jet_back = 0; m->jet_side = 0;
            m->twist_demand = 0; m->pitch_demand = 0;
        }
        if (s->avoid_next && s->avoid_side && s->avoid_len && !m->rule_fired && m->state != AI_ATTACK) {
            const float bearing = m->state == AI_TARGET ? v.enemy_bearing : v.has_goal ? v.goal_bearing : ac->mech.heading;
            avoid_obstacles(s, i, m, bearing, previous_turn, previous_throttle);
        }
        {
            const combat_unit *unit = &s->units[i];
            const int up = unit_up(s, i, m) && !unit->offline;
            const int reverse = ac->unit_class == 4 ? m->reverse :
                                s->anim_pl && ac->have_anim && s->anim_pl[i].cur == 2;
            const int32_t throttle = (int32_t)lrintf(m->thr_servo * 1024.0f);
            const int32_t top = (int32_t)lrintf(ac->speed * (64.0f / 182.0f));
            const int32_t input = (int32_t)lrintf(m->throttle * 1024.0f);
            const int32_t gain = (int32_t)lrintf(unit->speed_gain * 65536.0f);
            m->throttle_demand = up ? (float)(((int64_t)input * gain + 32768) >> 16) / 1024.0f : 0.0f;
            /* GBL 0x2824f derives the speed demand from the throttle servo
             * advanced this frame. Reverse changes the resulting speed. */
            m->speed_demand = up && throttle >= 32 && !unit->immobile ? throttle * top : 0;
            if (reverse) m->speed_demand = -(m->speed_demand >> 1);

            const int32_t turn = (int32_t)lrintf(m->turn * 65536.0f);
            const int high = unit->y - unit->ground > (s->centre_h ? s->centre_h[i] : 550.0f);
            m->leg_demand = 0;
            if (up && m->jet && unit->jets > 0 && !unit->no_jump && unit->jet_fuel >= 0.0f) {
                if (combat_jets_firing(unit, 1, dt, frame_ticks)) m->leg_demand = (turn / 1024) * 180;
            } else if (up && !high) {
                m->leg_demand = ground_leg_demand(turn, (int32_t)lrintf(m->spd_servo * (65536.0f / 182.0f)), 0);
            }
        }
        if (getenv("MW2_TEST_KILL")) {   /* tests: "ms:actor[,actor...]" - those actors die at ms with nothing blown off
                                          * (as the DOS "palex" cheat, GBL 0x46530 -> 0x25680 on the target: a standing wreck) */
            const char *kp = strchr(getenv("MW2_TEST_KILL"), ':');
            if (kp && s->now >= atoi(getenv("MW2_TEST_KILL")))
                for (kp++; *kp; kp += strcspn(kp, ",") + (kp[strcspn(kp, ",")] != 0)) if (atoi(kp) == i) self_destruct(s, i);
        }
        if (getenv("MW2_TEST_LEG") && s->now >= atoi(getenv("MW2_TEST_LEG")) && s->armed[i] && !s->units[i].loc_gone[7]) {   /* tests: the left leg shot off */
            int q; for (q = 0; q < 80 && !s->units[i].loc_gone[7]; q++) combat_hit(&s->units[i], 11, 8, 180.0f, &s->rng);
        }
        if (getenv("MW2_STARTUP_TRACE") && i < 256) {   /* TEST ONLY: each unit's first move (> 10 cm across), leg turn (> 1 deg),
                                                          * torso twist (> 1 deg), weapon fire and power-up ("up": dx / dz
                                                          * = how far it went while starting) against its start-up */
            static int32_t sx[256], sz[256]; static float sh[256]; static float first[256][5]; static int seen[256];
            int q, fire = 0;
            if (!seen[i]) { seen[i] = 1; sx[i] = ac->mech.origin[0]; sz[i] = ac->mech.origin[2]; sh[i] = ac->mech.heading; first[i][0] = first[i][1] = first[i][2] = first[i][3] = first[i][4] = -1; }
            for (q = 0; q < s->units[i].weapon_count; q++) if (s->units[i].weapons[q].state == CW_FIRING) fire = 1;
            {
                float dx = (float)(ac->mech.origin[0] - sx[i]), dz = (float)(ac->mech.origin[2] - sz[i]);
                int ev[5] = {dx * dx + dz * dz > 100.0f, fabsf(wrap180(ac->mech.heading - sh[i])) > 1.0f, fabsf(m->twist) > 1.0f, fire, s->online_at && !unit_starting(s, i, s->now)};
                static const char *const WHAT[5] = {"move", "turn", "twist", "fire", "up"};
                for (q = 0; q < 5; q++)
                    if (ev[q] && first[i][q] < 0) {
                        first[i][q] = (float)s->now / 1000.0f;
                        fprintf(stderr, "startup %s actor %d (%s %s) %s at %.2fs online %.2fs dx %.0f dz %.0f\n", s->actors[i].friendly ? "friend" : "enemy", i, ac->group, ac->skel,
                                WHAT[q], first[i][q], s->online_at ? s->online_at[i] / 1000.0f : 0.0f, dx, dz);
                    }
            }
        }
        if (getenv("MW2_AI_TRACE") && i == atoi(getenv("MW2_AI_TRACE")) && (s->now / dt_ms) % 10 == 0) {   /* tests: one AI every 10 steps */
            fprintf(stderr, "ai %.2fs actor %d at %d,%d y %.0f immobile %d heading %.1f turn %.0f avoid %.0f/%d goal %.1f\n", s->now / 1000.0, i, ac->mech.origin[0], ac->mech.origin[2], s->units[i].y, s->units[i].immobile,
                    ac->mech.heading, m->turn, s->avoid_side && s->avoid_side[i] ? m->turn : 0.0f, s->avoid_side ? s->avoid_side[i] : 0, v.has_goal ? v.goal_bearing : -999.0f);
            fprintf(stderr, "ai %.2fs actor %d %s man %d (prev %d) thr %.2f%s speed %.0f twist %.1f->%.1f pitch %.1f->%.1f lock %#x tgt %d fire %d heat %.1f\n",
                    s->now / 1000.0, i, ai_state_name(m->state), m->man, m->prev_man, m->throttle, m->reverse ? " REV" : "", m->speed,
                    m->twist, m->twist_demand, m->pitch, m->pitch_demand, m->lock, m->tgt, m->wants_fire, s->units[i].heat);
        }
    }

    /* GBL 0x15e79 advances the moving pieces after the unit controllers. */
    debris_step(s, frame_ticks);
    if (s->paths && s->world) paths_step(s);   /* GBL 0x15e7e runs the scene's object tasks. */
    mtbl_logic_step(&s->logic, s->now, &w);
    apply_node_updates(s);
    /* mission end (engine 0x10009f50 for the player's star; the DOS end below, MW2.EXE 0x16e80) */
    if (!s->ending) {
        if (s->logic.result[0]) s->outcome = s->logic.result[0];
        if (s->debug_invulnerable && s->player_unit.destroyed) s->player_unit.destroyed = 0;
        if (s->player_unit.destroyed && !s->player_counted) {   /* 0x10016280: the player's group, the player included */
            s->player_counted = 1;
            car_inc(s, 0x22);   /* GBL 0x25680 on the player too: a friendly (0x2b5c0 == 0) 'Mech destroyed, +0x22 (USERSTAR's
                                 * GPS flags 0x400 - the DOS shell's and the port's - pass car_counted) */
            car_inc(s, s->player_unit.ejected == 1 ? 0x36 : 0x34);
        }
        if (s->player_unit.intact_out && !s->eject_at) s->eject_at = s->now > 0 ? s->now : 1;
        /* engine 0x1000a9b0: the mission's end waits until the radio queue is empty (DAT_1024f6bc), so the last lines
         * play out first; a destroyed player ends at once (0x10019131); an ejected one (state 5) 0x389 ticks later
         * (0x1001adf0 - DOSBox: "Press CTRL-Q to exit..." 5-6 s after Ctrl+Alt+e) */
        if (s->eject_at && s->now - s->eject_at < 0x38e * 1000 / 182) { /* the ejection camera runs (GBL 0x28695: param +0x8c =
                                                                       * the clock + 0x38e at state 5's first run, then
                                                                       * the end flag DAT_000a669c; the 3Dfx DLL's 0x389) */ }
        else if ((s->logic.result[0] && !s->radio_busy) || s->player_unit.destroyed) {
            char line[96];
            /* DOS MW2.EXE 0x16e80 (the star results): with the end flag set (DAT_0009620c: the player destroyed, state 4,
             * at once; ejected, state 5, 0x38e ticks on) the player's star still unresolved fails - "Mission failed" and
             * the table's failure line (0x164f0), DOSBox: shown 0.5 s after Ctrl+Alt+x. (The 3Dfx DLL's 0x1000a9b0 lacks
             * the branch; kept per the user's report - docs/reference/dos_selfdestruct_mission_failed.png) */
            if (s->player_unit.destroyed && !s->logic.result[0]) {
                s->logic.result[0] = 3;
                s->logic.result_time[0] = (int32_t)s->now;
                s->outcome = 3;
            }
            s->ending = 1;
            s->player_lost = s->player_unit.destroyed;
            s->end_flush_at = s->now + 0x108 * 1000 / 182;   /* 0x100374e0: radio flushed 264 ticks in */
            s->ending_at = s->now;
            snprintf(line, sizeof line, "%6.1fs %s", s->now / 1000.0, s->outcome ? msim_outcome_text(s) : "player destroyed: mission over");
            if (s->log) s->log(s->log_user, line);
            /* the star's outcome line (0x10009f50): MTBL header +0x12 on success, +0x1d on failure, BET68 for time
             * exceeded - queued at priority 0x50, so it survives the flush */
            if (s->outcome) {   /* 0x165e0: with the text "Mission successful" / "Mission failed" / "Mission time exceeded" */
                const char *o = s->outcome == 2 ? s->logic.tables[0].win_sound : s->outcome == 3 ? s->logic.tables[0].lose_sound : "BET68";
                if (s->on_radio_msg) s->on_radio_msg(s->shot_user, o, msim_outcome_text(s));
                else if (o[0] && s->on_radio) s->on_radio(s->shot_user, o);
            }
            s->dos_resolved_s = (s->logic.result_time[0] > 0 ? s->logic.result_time[0] : s->now) / 1000;   /* star +8 */
        }
    } else if (!s->over) {
        /* DOS 0x16fbe..0x1703b: with no radio line playing (DAT_00097ddc), past 3 s the prompt (0x11020: 0x1554 ticks,
         * priority 100) once; past 0x14 s the loop's end (DAT_00095864 += 2) */
        int el = (int)(s->now / 1000) - (int)s->dos_resolved_s;
        if (!s->radio_busy) {
            if (!s->dos_prompted && el > 3) {
                s->dos_prompted = 1;
                if (s->on_message) s->on_message(s->message_user, "Press any key to exit...", -0x1554);
            } else if (el > 0x14) {
                s->over = 1;
                s->ended_at = s->now;
            }
        }
    }

}

void msim_free(msim *s)
{
    free(s->fxd); s->fxd = NULL;
    free(s->fxw); s->fxw = NULL;
    free(s->units);
    free(s->armed);
    free(s->height);
    free(s->wreck_until); s->wreck_until = NULL;
    free(s->msg_seen); s->msg_seen = NULL;
    free(s->twist_limit);
    free(s->minds);
    free(s->cmd); free(s->online_at); free(s->radius); free(s->fly_seen); free(s->scattered); s->scattered = NULL; free(s->centre_h); free(s->draw_lift); free(s->fly_y); free(s->ai_who); free(s->powered_down); free(s->unit_flank); free(s->seen_node); free(s->cmd_target); free(s->engage); free(s->mate_target); free(s->defend_leg);
    free(s->bld);
    free(s->inspected);
    free(s->provoked);
    free(s->anim_pl);
    free(s->bump_with);
    free(s->aim); s->aim = NULL;
    free(s->contact_frac); s->contact_frac = NULL;
    free(s->contact_acc); s->contact_acc = NULL;
    free(s->across); s->across = NULL;
    free(s->contact_hold); s->contact_hold = NULL;
    s->minds = NULL;
    free(s->air_speed); s->air_speed = NULL;
    free(s->obstacle_part); s->obstacle_part = NULL; s->world = NULL;
    world3d_paths_free(s->paths); s->paths = NULL;
    terrain_release(s->terrain); s->terrain = NULL;
    free(s->clist_seq); s->clist_seq = NULL; s->clist_seq_n = 0;
    free(s->obstacles); free(s->avoid_next); free(s->avoid_side); free(s->avoid_len);
    s->obstacles = NULL; s->avoid_next = s->avoid_len = NULL; s->avoid_side = NULL;
    s->twist_limit = NULL;
    if (s->pl_mech_ok) mech3d_free(&s->pl_mech);
    if (s->pl_pit_ok) mech3d_free(&s->pl_pit);
    mech3d_free(&s->pl_wreck);
    if (s->col_lod) {
        int k, r;
        for (k = 0; k < s->actor_count; k++) for (r = 0; r < 3; r++) if (s->col_lod_ok[k][r] == 1) mech3d_free(&s->col_lod[k][r]);
    }
    free(s->col_lod); s->col_lod = NULL; free(s->col_lod_ok); s->col_lod_ok = NULL; free(s->col_repr); s->col_repr = NULL;
    s->pl_pit_ok = 0;
    s->units = NULL;
    s->armed = NULL;
    s->height = NULL;
    s->pl_mech_ok = 0;
}

int msim_nearest_enemy(const msim *s, float *distance)
{
    int i, best = -1;
    float bd = combat_max_range(&s->player_unit);
    for (i = 0; i < s->actor_count; i++) {
        float dx, dz, d;
        if (!s->armed[i] || s->units[i].destroyed || s->units[i].weapon_count == 0 || s->actors[i].friendly) continue;
        dx = (float)s->actors[i].mech.origin[0] - s->player[0];
        dz = (float)s->actors[i].mech.origin[2] - s->player[2];
        d = sqrtf(dx * dx + dz * dz);
        if (d <= bd) { bd = d; best = i; }
    }
    if (distance) *distance = bd;
    return best;
}

/* world position of a vertex of a posed part */
static void part_vertex(const mech3d_part *p, const wtb_vertex *v, float out[3])
{
    if (p->has_rot) {
        const float *R = p->rot;
        out[0] = R[0] * v->x + R[1] * v->y + R[2] * v->z + (float)p->pos[0];
        out[1] = R[3] * v->x + R[4] * v->y + R[5] * v->z + (float)p->pos[1];
        out[2] = R[6] * v->x + R[7] * v->y + R[8] * v->z + (float)p->pos[2];
    } else {
        float c = cosf(p->yaw * 3.14159265f / 180.0f), sn = sinf(p->yaw * 3.14159265f / 180.0f);
        out[0] = c * v->x + sn * v->z + (float)p->pos[0];
        out[1] = (float)v->y + (float)p->pos[1];
        out[2] = -sn * v->x + c * v->z + (float)p->pos[2];
    }
}

/* segment o + t*d, t in [0,1] against triangle (Moller-Trumbore); returns t or -1 */
static float seg_tri(const float o[3], const float d[3], const float a[3], const float b[3], const float c[3])
{
    float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    float pv[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
    float det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2], inv, tv[3], u, v, qv[3], t;
    if (fabsf(det) < 1e-6f) return -1;
    inv = 1.0f / det;
    tv[0] = o[0] - a[0]; tv[1] = o[1] - a[1]; tv[2] = o[2] - a[2];
    u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
    if (u < 0 || u > 1) return -1;
    qv[0] = tv[1] * e1[2] - tv[2] * e1[1]; qv[1] = tv[2] * e1[0] - tv[0] * e1[2]; qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
    v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) * inv;
    if (v < 0 || u + v > 1) return -1;
    t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
    return (t >= 0 && t <= 1) ? t : -1;
}

/* nearest part of `m` hit by the segment; returns its OBJL group (0 if none hit) and t */
static int seg_mech(const mech3d *m, const float o[3], const float d[3], float *tbest)
{
    int i, k, j, group = 0;
    *tbest = 2;
    for (i = 0; i < m->part_count; i++) {
        const mech3d_part *p = &m->parts[i];
        const wtb_object *ob;
        if (p->model.object_count < 1) continue;
        ob = &p->model.objects[0];
        for (k = 0; k < ob->poly_count; k++) {
            const wtb_poly *q = &ob->polys[k];
            float A[3], B[3], C[3], t;
            if (q->n < 3) continue;
            part_vertex(p, &ob->verts[q->idx[0]], A);
            for (j = 1; j + 1 < q->n; j++) {
                part_vertex(p, &ob->verts[q->idx[j]], B);
                part_vertex(p, &ob->verts[q->idx[j + 1]], C);
                t = seg_tri(o, d, A, B, C);
                if (t >= 0 && t < *tbest) { *tbest = t; group = p->group > 0 ? p->group : 3; }
            }
        }
    }
    return *tbest <= 1 ? group : 0;
}


/* the volley's muzzle flashes at the weapon (engine 0x10043aa8: the weapon table's two muzzle types) */
static void muzzle(msim *s, int weapon, const float from[3], const mech3d *m, int slot, float heading)
{
    int k;
    if (!s->on_effect) return;
    /* the flash takes the mount node's world orientation (0x10045cc0 -> 0x10045d00 -> 0x10044a70) */
    if (m) { mech3d_mount_rot(m, slot, heading, s->fx_rot); s->fx_rot_ok = 1; }
    for (k = 0; k < 2; k++) {
        int t = fx_muzzle(weapon, k);
        if (t >= 0) fx_start(s, t, from);   /* GBL 0x52010 -> 0x52040: the pool as any effect */
    }
    s->fx_rot_ok = 0;
}

/* weapon table +0x18 (3dfx MW2.DLL 0x1025a6d8 + 0x58 i): LRM 20/15/10/5, Streak SRM-6/4/2, Narc */
static const unsigned char GUIDED[31] = {1,1,1,1, 0,0,0, 1,1,1, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 1, 0,0};
int msim_weapon_guided(int w)
{
    const sim_weapon_gx *x = sim_wx(w);   /* GBL: its table's +0x28 */
    if (x) return x->guided;
    return w >= 0 && w < 31 && GUIDED[w];
}

/* weapon table +0x3c / +0x40: the lock's range window, cm */
static int lock_min(int w) { return w >= 0 && w < 35 ? sim_weapons[w].field3c : 0; }   /* GBL: +0x4c */
#define LOCK_MIN_OF(w) lock_min(w)
static void car_inc(msim *s, int off);

/* the player's collision pieces: the cockpit set while the view is the cockpit (see msim_init), else the full model */
static mech3d *player_hull(msim *s)
{
    if (s->player_unit.destroyed && !s->player_unit.intact_out && s->pl_wreck_ok) return &s->pl_wreck;
    return s->pl_pit_ok && s->player_cockpit ? &s->pl_pit : &s->pl_mech;
}
/* an actor's pieces in the collision list: those of the representation it is drawn at (3Dfx 0x100267d0 picks it each frame,
 * 0x10026330 -> 0x10026430 swaps the node objects: 0x10029a00 takes the old pieces out of the list, 0x1000db80 /
 * 0x1000ffd0(6) puts the new ones in; DOS 0x37580 -> 0x37060 -> 0x37190 alike) */
int msim_unit_repr(const msim *s, int k)
{
    return s->col_repr && k >= 0 && k < s->actor_count ? s->col_repr[k] : 0;
}
const mech3d *msim_unit_hull(const msim *s, int k)
{
    int r = msim_unit_repr(s, k);
    return r > 0 && s->col_lod && s->col_lod_ok[k][r - 1] == 1 ? &s->col_lod[k][r - 1] : &s->actors[k].mech;
}

const mech3d *msim_debris_model(const msim *s, const msim_debris *d)
{
    const int r = d->repr, k = d->actor;
    if (k < 0) {
        if (r == 4) return &s->pl_pit;
        if (r == 1) return &s->pl_wreck;
        return &s->pl_mech;
    }
    return r > 0 ? &s->col_lod[k][r - 1] : &s->actors[k].mech;
}

static int pose_unit_lod(msim *s, int k, int r)
{
    if (!s->col_lod || !s->col_lod_ok) return 0;
    const world_actor *ac = &s->actors[k];
    for (; r > 0; r--) {
        mech3d *m = &s->col_lod[k][r - 1];
        unsigned char *loaded = &s->col_lod_ok[k][r - 1];
        if (!*loaded && s->arch) {
            *loaded = mech3d_load(s->arch, ac->skel, r, m) == 0 && m->part_count > 0 ? 1 : 2;
            if (*loaded == 1) mech3d_use_skeleton(m, &ac->mech);
            else mech3d_free(m);
        }
        if (*loaded == 1) {
            pose_hull(m, &ac->mech);
            break;
        }
    }
    return r;
}

static const mech3d *shot_unit_hull(msim *s, int unit)
{
    if (msim_wreck_scattered(s, unit) || (unit < 0 ? !s->pl_mech_ok : !s->armed[unit])) return NULL;
    return unit < 0 ? player_hull(s) : msim_unit_hull(s, unit);
}
/* each step, after the posing: every actor's representation by the camera (cam_eye / cam_a0; unset, the player's eye at
 * the 640 reference 2.0) - 3Dfx 0x100267d0: destroyed (+0x14 bit 2) 1; else the slant distance from the camera (0x1001d970)
 * against cam_a0 x 3600 / 8500 / 22500 (0x10247694..9c): 0 / 1 / 2 / 3. DOS 0x37580 (GBL 0x37fa0, the same code): the same thresholds
 * (camera +0xb8 = zoom x half-width / (quality x 160), 0x3f1c1, 16.16) but at most one unit at 0 and few at 1: pass 1
 * keeps the nearest by LEVEL distance (0x2ab60's second length) as a running minimum from t0 - each new lowest moves the
 * earlier ones down (n1 -> n2 -> n3); pass 2: n1 with slant d < t0 -> 0; n2, or n3 with d < t1 -> 1; with n2 or n3 unset,
 * d < t1 while fewer than 3 have 1 -> 1; else 2, or 3 from t2. The player (in the cockpit 4, player_hull) is not one of
 * them here: outside the cockpit the port keeps its full model (the chase camera is nearer than t0) */
static void collision_lods(msim *s)
{
    float cam[3], a0 = s->cam_ok && s->cam_a0 > 0 ? s->cam_a0 : 2.0f;
    int k, n = s->actor_count, n1 = -1, n2 = -1, n3 = -1, cnt = 0;
    float hmin = a0 * 3600.0f;
    if (!s->col_repr || n <= 0) return;
    if (s->cam_ok) memcpy(cam, s->cam_eye, sizeof cam);
    else if (s->player_eye_ok) memcpy(cam, s->player_eye, sizeof cam);
    else { cam[0] = s->player[0]; cam[1] = s->player_unit.y + s->player_centre_h; cam[2] = s->player[2]; }
    for (k = 0; k < n; k++) {
        const world_actor *ac = &s->actors[k];
        float dx = (float)ac->mech.origin[0] - cam[0], dy = s->units[k].y - cam[1], dz = (float)ac->mech.origin[2] - cam[2];
        float h = sqrtf(dx * dx + dz * dz);   /* the level distance (the pass below takes the slant one) */
        int r;
        (void)dy;
        if (s->armed[k] && s->units[k].destroyed && !s->units[k].intact_out) { s->col_repr[k] = 1; continue; }   /* +0x14 bit 2 */
        if (s->no_col_lod) { s->col_repr[k] = 0; continue; }
        r = -2;   /* (the 3Dfx DLL's plain distance rule is not GBL's) */
        if (h < hmin) { hmin = h; n3 = n2; n2 = n1; n1 = k; }
        s->col_repr[k] = (unsigned char)(r < 0 ? 0xfe : r);
    }
    if (!s->no_col_lod) {
        int32_t t0 = (int32_t)(a0 * 3600.0f), t1 = (int32_t)(a0 * 8500.0f), t2 = (int32_t)(a0 * 22500.0f);
        for (k = 0; k < n; k++) {
            const world_actor *ac = &s->actors[k];
            float dx = (float)ac->mech.origin[0] - cam[0], dy = s->units[k].y - cam[1], dz = (float)ac->mech.origin[2] - cam[2];
            int32_t d = (int32_t)sqrtf(dx * dx + dy * dy + dz * dz);
            int r;
            if (s->col_repr[k] != 0xfe) continue;
            if (k == n1 && d < t0) r = 0;
            else if (k == n2 || (k == n3 && d < t1)) { r = 1; cnt++; }
            else if ((n2 < 0 || n3 < 0) && d < t1 && cnt < 3) { r = 1; cnt++; }
            else r = d >= t2 ? 3 : 2;
            s->col_repr[k] = (unsigned char)r;
        }
    }
    for (k = 0; k < n && s->col_lod; k++)
        s->col_repr[k] = (unsigned char)pose_unit_lod(s, k, s->col_repr[k]);
}
/* the engine's tick clock (DAT_1024ab44) */
static int32_t sim_ticks(const msim *s) { return (int32_t)((int64_t)s->now * 182 / 1000); }
/* 0x1003b740: an integer servo step - the 32-bit product (imul), divided toward zero (idiv), snapped to the target
 * when the step reaches or passes it */
static int32_t iservo_step(msim_iservo *v, int32_t now)
{
    v->value = msim_fixed_servo(v->value, v->target, v->tau > 0 ? v->tau : 1, now - v->t);
    v->t = now;
    return v->value;
}
/* 0x10044810: one aim range update. The +0xa8 servo first (its value +0xb0, the hit range, back toward 50000 with tau
 * 20 s); then the aim ray: a unit struck (object class 0x300) sets +0xb0 to the distance, 2000 at the least
 * (0x10248598; nothing struck, or something else nearer: +0xb0 keeps its value); the +0x98 servo (value +0xa0) then
 * follows +0xb0 with tau 0.2 s. Both set up at 50000 (0x10018a20 -> 0x1003b700: tau = seconds x 181). Returns +0xa0. */
static float aim_range_step(msim *s, msim_aim *a, int hit, float dist)
{
    int32_t now = sim_ticks(s);
    if (!a->ok) {
        a->range.t = a->conv.t = 0;   /* set up with the unit at the mission's start (0x10018a20) */
        a->range.target = a->range.value = a->conv.target = a->conv.value = 50000;
        a->range.tau = 3640; a->conv.tau = 36;   /* GBL 0x24eef / 0x24f15: 0.2 s and 20 s -> 0x4a990 chop(x 182) (the DLL 3620) */
        a->ok = 1;
    }
    iservo_step(&a->range, now);
    if (hit) a->range.value = dist <= 2000.0f ? 2000 : (int32_t)dist;   /* _ftol */
    a->conv.target = a->range.value;
    return (float)iservo_step(&a->conv, now);
}
static int shot_objects(msim *s, const float o[3], const float dv[3], float *tb, int *part, int projectile_step, float contact[3]);
static int shot_debris(const msim *s, const float o[3], const float dv[3], float *nearest, float contact[3]);
static int shot_thing(const msim *s, int part);
static int32_t dos_hull_entry(const mech3d *m, const int32_t start[3], const int32_t delta[3],
                              int32_t length, unsigned gone, int *group, int *node);
static int projectile_hull_hit(const mech3d *m, const float o[3], const float d[3],
                            unsigned gone, float *t, int *group, int *node, float contact[3]);
static void projectile_ground_contact(const float start[3], const float delta[3], float ground, float out[3]);
static void bullet_impact_position(const float start[3], const float move[3], float at[3]);
static void aim_point(const float eye[3], const float direction[3], int32_t range, float point[3]);

/* GBL 0x544b0 uses one ray with the direction and length set by 0x545e0. */
static int aim_ray(msim *s, int self, const float from[3], const float dir[3], float *dist)
{
    const int32_t ray_length = 150000;
    int32_t start[3], delta[3], best = INT32_MAX;
    float origin[3], ray[3], at[3];
    int hitq = -2, hitb = -1, part = -1;
    aim_point(from, dir, ray_length, at);
    for (int axis = 0; axis < 3; axis++) {
        start[axis] = (int32_t)lrintf(from[axis]);
        origin[axis] = (float)start[axis];
        delta[axis] = (int32_t)at[axis] - start[axis];
        ray[axis] = (float)delta[axis];
    }
    for (int q = -1; q < s->actor_count; q++) {
        if (q == self) continue;
        const mech3d *m = shot_unit_hull(s, q);
        if (!m) continue;
        const unsigned gone = mech3d_fly_mask(q < 0 ? s->player_unit.loc_gone : s->units[q].loc_gone);
        int group;
        const int32_t hit = dos_hull_entry(m, start, delta, ray_length, gone, &group, NULL);
        if (hit < best) {
            hitq = q;
            best = hit;
        }
    }
    float portion = best == INT32_MAX ? 2.0f : (float)best / ray_length;
    if (s->world && s->terrain && shot_objects(s, origin, ray, &portion, &part, 0, at)) {
        hitq = -2;
        hitb = shot_thing(s, part);
        best = (int32_t)lrintf(portion * ray_length);
    } else if (hitq != -2) {
        aim_point(origin, dir, best, at);
    }
    int hit = hitq != -2 || hitb >= 0;
    if (hit && los_blocked(s, origin[0], origin[1], origin[2], at[0], at[1], at[2], -1)) hit = 0;
    if (hit && self == -1 && (hitq < 0 || !s->units[hitq].destroyed)) {
        s->reticle_actor = hitq >= 0 ? hitq : -1;
        s->reticle_bld = hitb;
    }
    *dist = (float)(best == INT32_MAX ? ray_length : best);
    return hit;
}

/* GBL MW2.EXE's vector length (0x40500's normalise, 0x51cd0's distance): the octagonal estimate (4 max + mid + min) / 4 of
 * the axis offsets - a "unit" vector off the axes is up to 1 / 0.866 long (DOS integer >> 2; here as floats) */
static float oct_len(float x, float y, float z)
{
    float a = fabsf(x), b = fabsf(y), c = fabsf(z), t;
    if (a < b) { t = a; a = b; b = t; }
    if (a < c) { t = a; a = c; c = t; }
    return (a * 4.0f + b + c) * 0.25f;
}
static int gbl_missile_kind(int w)
{
    const int kind = combat_weapon_kind(w);
    return kind == 3 || kind == 4 || kind == 9 || kind == 10 || kind == 12;
}

/* GBL 0x40500 uses octagonal lengths in the units of each input vector. */
static int64_t projectile_oct_length(const int64_t v[3])
{
    const int64_t x = llabs(v[0]), y = llabs(v[1]), z = llabs(v[2]);
    const int64_t largest = x > y ? (x > z ? x : z) : (y > z ? y : z);
    return (3 * largest + x + y + z) / 4;
}

static int64_t projectile_mul_round(int64_t a, int64_t b)
{
    return (a * b + 32768) >> 16;
}

/* GBL 0x28ff0 and 0x409f0 build three impact keys from a fixed-point normal. */
void msim_camera_jolt_start(msim_camera_jolt *jolt, const int32_t direction[3], int32_t now)
{
    if (jolt->active) return;
    const int64_t vector[3] = {direction[0], direction[1], direction[2]};
    const int64_t length = projectile_oct_length(vector);
    int32_t normal[3] = {0};
    *jolt = (msim_camera_jolt){.stamp = now, .active = 1};
    for (int i = 0; i < 3; i++) {
        if (length) normal[i] = (int32_t)(vector[i] * 65536 / length);
        jolt->key[i] = (int32_t)projectile_mul_round(normal[i], -25);
    }
    jolt->key[3] = normal[0] == 0 && normal[2] == 0 ? normal[1] * 30 : (normal[1] - normal[2]) * 5;
}

/* GBL 0x406b0 counts the impact frame toward the first key, even though
 * the absolute-tick servo has no elapsed time on that first update. */
int msim_camera_jolt_step(msim_camera_jolt *jolt, int32_t now, int32_t ticks, int32_t offset[4])
{
    static const int32_t duration[] = {36, 91, 36};
    /* The 91-tick key converts to seconds and back before truncation. */
    static const int32_t interval[] = {36, 90, 36};
    int phase = jolt->phase;
    if (!jolt->active || phase == 3) {
        jolt->active = 0;
        memset(offset, 0, sizeof jolt->offset);
        return 0;
    }
    int32_t advance = now - jolt->stamp;
    jolt->stamp = now;
    jolt->elapsed += ticks;
    if (jolt->elapsed >= duration[phase]) {
        jolt->elapsed = 0;
        if (++jolt->phase < 3) {
            phase = jolt->phase;
            advance = 0;
        }
    }
    for (int i = 0; i < 4; i++) {
        const int32_t goal = phase == 0 ? jolt->key[i] : phase == 1 ? -(jolt->key[i] >> 1) : 0;
        offset[i] = jolt->offset[i] = msim_fixed_servo(jolt->offset[i], goal, interval[phase], advance);
    }
    return 1;
}

/* GBL 0x54650 takes the eye's yaw and the controller's full pitch. */
static void aim_direction(float yaw, float pitch, float direction[3])
{
    const int32_t yaw16 = (int32_t)lrintf(yaw * 65536.0f);
    const int32_t pitch16 = (int32_t)lrintf(-pitch * 65536.0f);
    const int64_t level = dos_cos(pitch16);
    direction[0] = (float)((dos_r29(dos_sin(yaw16) * level) + 4096) >> 13) / 65536.0f;
    direction[1] = (float)((-dos_sin(pitch16) + 4096) >> 13) / 65536.0f;
    direction[2] = (float)((dos_r29(dos_cos(yaw16) * level) + 4096) >> 13) / 65536.0f;
}

static void aim_point(const float eye[3], const float direction[3], int32_t range, float point[3])
{
    for (int axis = 0; axis < 3; axis++)
        point[axis] = (float)(lrintf(eye[axis]) + projectile_mul_round((int32_t)(direction[axis] * 65536.0f), range));
}

static float aim_eye_yaw(const mech3d *mech)
{
    return (float)dos_atan2((int32_t)llround((double)mech->eye_rot[2] * (1 << 29)),
                            (int32_t)llround((double)mech->eye_rot[8] * (1 << 29))) / 65536.0f;
}

/* GBL 0x2797f aims the arm assembly at the convergence point using the
 * eye and pivot positions from before the object tree advances. */
float msim_arm_pitch(const mech3d *mech, float pitch, int32_t range)
{
    if (!mech->eye_ok || !mech->gun_pivot_ok) return 0;
    float direction[3], point[3];
    aim_direction(aim_eye_yaw(mech), pitch, direction);
    aim_point(mech->eye_pos, direction, range > 0 ? range : 50000, point);
    const int32_t x = (int32_t)lrintf(point[0] - mech->gun_pivot[0]);
    const int32_t y = (int32_t)lrintf(point[1] - mech->gun_pivot[1]);
    const int32_t z = (int32_t)lrintf(point[2] - mech->gun_pivot[2]);
    const int32_t length = approx_len3_dos(x, y, z);
    if (length <= 0) return 0;
    const int32_t sine = (int32_t)((int64_t)y * (1 << 29) / length);
    const int32_t tilt = (int32_t)lrintf(-pitch * 65536.0f) >> 1;
    return (float)(dos_asin(sine) + tilt) / 65536.0f;
}

static void player_aim_scan(msim *s)
{
    if (!s->player_aim_free || s->player_unit.destroyed) return;
    const float body[3] = {s->player[0], s->player_unit.y + 665.0f, s->player[2]};
    const int use_eye = s->player_eye_ok && !getenv("MW2_AIM_BODY");
    const int use_previous = use_eye && s->player_eye_prev_ok;
    const float *origin = use_previous ? s->player_eye_prev : use_eye ? s->player_eye : body;
    const float yaw = use_previous ? s->player_yaw_prev : s->player_aim_yaw;
    float direction[3], range;
    /* GBL 0x2796c scans before it poses the eye and advances the other units.
     * The release at 0x54570 uses that range from the newly posed eye. */
    aim_direction(yaw, s->player_aim_pitch, direction);
    const int hit = aim_ray(s, -1, origin, direction, &range);
    s->player_conv = aim_range_step(s, &s->player_aim, hit, range);
    memcpy(s->player_eye_prev, s->player_eye, sizeof s->player_eye_prev);
    s->player_yaw_prev = s->player_aim_yaw;
    s->player_eye_prev_ok = use_eye;
}

/* GBL 0x53823 and 0x54730: normalize the course, apply lateral dispersion,
 * then advance the shot along the course by twice the pool geometry's radius. */
static void projectile_launch(msim_shot *sh, const float from[3], const float to[3], int speed, int radius, int offset)
{
    int64_t direction[3], across[3], pitch[3], position[3];
    for (int i = 0; i < 3; i++) {
        position[i] = (int64_t)from[i];
        direction[i] = (int64_t)to[i] - position[i];
    }
    const int64_t length = projectile_oct_length(direction);
    if (length) {
        for (int i = 0; i < 3; i++) direction[i] = direction[i] * 65536 / length;
    }

    across[0] = -direction[2];
    across[1] = 0;
    across[2] = direction[0];
    const int64_t level_length = projectile_oct_length(across);
    if (level_length) {
        across[0] = across[0] * 65536 / level_length;
        across[2] = across[2] * 65536 / level_length;
    }

    pitch[0] = projectile_mul_round(direction[1], across[2]);
    pitch[1] = projectile_mul_round(direction[2], across[0]) + projectile_mul_round(direction[0], across[2]);
    pitch[2] = -projectile_mul_round(direction[1], across[0]);
    for (int i = 0; i < 3; i++) {
        position[i] += projectile_mul_round(offset, across[i]);
        position[i] += projectile_mul_round(offset, pitch[i]);
        position[i] += projectile_mul_round(2 * (int64_t)radius, direction[i]);
    }
    sh->x = (float)position[0]; sh->y = (float)position[1]; sh->z = (float)position[2];
    sh->vx = (double)(direction[0] * speed) / 65536.0;
    sh->vy = (double)(direction[1] * speed) / 65536.0;
    sh->vz = (double)(direction[2] * speed) / 65536.0;
}

static void count_round(msim *s, int owner)
{
    if (owner == -1) car_inc(s, 0x13);
    if (owner == -1 || (owner >= 0 && owner < s->actor_count && s->actors[owner].alliance == 0))
        car_inc(s, 0x2a);
}

static msim_shot *spawn_shot_h(msim *s, int weapon, int owner, const float from[3], const float to[3], float age, int homing)
{
    const int speed = (int)combat_weapon_speed(weapon);
    const int kind = combat_weapon_kind(weapon);
    if (speed <= 0 || kind < 0 || kind >= 16) return NULL;
    /* GBL 0x5385e records each attempted round before looking for a free slot. */
    count_round(s, owner);
    if (s->shot_count >= MSIM_MAX_SHOTS) return NULL;
    /* GBL 0x53823 takes the first free projectile slot of this kind. */
    uint64_t used = 0;
    for (int q = 0; q < s->shot_count; q++) {
        const msim_shot *shot = &s->shots[q];
        if (combat_weapon_kind(shot->weapon) == kind && shot->pool >= 0 && shot->pool < 64)
            used |= UINT64_C(1) << shot->pool;
    }
    int pool = 0;
    while (pool < s->gbl_pool[kind] && (used >> pool & 1)) pool++;
    if (pool >= s->gbl_pool[kind]) return NULL;

    /* Keep live projectiles in the slot order used by 0x51660. */
    const int slot = s->pool_slot[kind][pool];
    int index = s->shot_count;
    while (index > 0 && s->shots[index - 1].pool_slot > slot) index--;
    msim_shot *sh = &s->shots[index];
    memmove(sh + 1, sh, (size_t)(s->shot_count - index) * sizeof *sh);
    s->shot_count++;
    *sh = (msim_shot){.pool = pool, .pool_slot = slot};
    const int missile = gbl_missile_kind(weapon);
    const int offset = missile ? (int)dos_roll(s, 200) - 100 : 0;
    const sim_weapon_gx *gx = sim_wx(weapon);
    const int radius = gx && (gx->flags & 0x40) ? 0 : (int)s->pool_r[kind][sh->pool];
    projectile_launch(sh, from, to, speed, radius, offset);
    sh->life = (float)combat_weapon_life(weapon) - age;
    sh->weapon = weapon;
    sh->owner = owner;
    sh->ax = sh->az = 0;
    sh->ay = (float)(-combat_weapon_drop(weapon) * combat_gravity_fixed(s->planet.gravity_g)) / 65536.0f;
    sh->homing = msim_weapon_guided(weapon) ? homing : -2;   /* 0x100437a0: the mech's target when guided and locked */
    sh->age = age;   /* 0x53957: elapsed ticks carried by the weapon slot */
    sh->prox = 0;
    sh->first = 0;
    sh->ams_d = -1;
    sh->id = ++s->shot_serial;
    sh->cpa = -1;
    /* GBL 0x53aa3: the newest player launch supplies the F9/F10 candidate. */
    if (owner == -1) s->player_last_shot = missile ? sh->id : 0;
    return sh;
}

/* ---- GBL: the anti-missile system (weapon 29; fn0 0x54943, fn1 0x54aa3 -> 0x54bb0, toggle 0x548d0) ---------------- */
/* A unit's object position (+0x50..+0x58). */
static void unit_centre(const msim *s, int u, float c[3])
{
    c[0] = u < 0 ? s->player[0] : (float)s->actors[u].mech.origin[0];
    c[1] = msim_unit_centre_y(s, u);
    c[2] = u < 0 ? s->player[2] : (float)s->actors[u].mech.origin[2];
}
/* 0x2b5c0: the unit's alliance (the player's side is 0) */
static int unit_alliance(const msim *s, int u) { return u < 0 ? 0 : s->actors[u].alliance; }
/* an enemy missile (kind 3 4 9 10 12, its owner of another alliance) within 500 m (the octagonal estimate < 50001):
 * *d the distance, the return 2 when closing (its velocity . (unit - missile) > 0), 1 not closing, 0 no threat */
static int ams_threat(const msim *s, int u, const float c[3], const msim_shot *sh, int32_t *distance)
{
    if (!gbl_missile_kind(sh->weapon) || sh->life <= 0) return 0;
    if (sh->owner == u || unit_alliance(s, sh->owner) == unit_alliance(s, u)) return 0;
    const int64_t delta[3] = {
        (int64_t)lrintf(c[0]) - (int64_t)lrintf(sh->x),
        (int64_t)lrintf(c[1]) - (int64_t)lrintf(sh->y),
        (int64_t)lrintf(c[2]) - (int64_t)lrintf(sh->z),
    };
    const int64_t length = projectile_oct_length(delta);
    if (length > 50000) return 0;
    *distance = (int32_t)length;
    /* GBL 0x54a29 and 0x54c9a test the low 32 bits of the 16.16 dot product. */
    const uint32_t dot = (uint32_t)llround(sh->vx * 65536.0) * (uint32_t)delta[0] +
                         (uint32_t)llround(sh->vy * 65536.0) * (uint32_t)delta[1] +
                         (uint32_t)llround(sh->vz * 65536.0) * (uint32_t)delta[2];
    return dot && dot < UINT32_C(0x80000000) ? 2 : 1;
}
/* fn0 0x54943, every frame from the weapon step (state 2 units only): an AMS slot armed (state 1) with an enemy missile
 * within 500 m closing on the unit starts its volley (state 2, per volley 24 rounds, timer 0) - the bursts follow from
 * the release loop (combat.c ams_release) */
static void gbl_ams_scan(msim *s, int u)
{
    combat_unit *cu = u < 0 ? &s->player_unit : &s->units[u];
    float c[3];
    int32_t d;
    int k, q;
    if (cu->destroyed || cu->shutdown || cu->offline) return;
    for (k = 0; k < cu->weapon_count; k++) {
        combat_weapon *cw = &cu->weapons[k];
        if (!combat_weapon_is_ams(cw->weapon) || cw->state != CW_READY) continue;
        unit_centre(s, u, c);
        for (q = 0; q < s->shot_count; q++)
            if (ams_threat(s, u, c, &s->shots[q], &d) == 2) {
                cw->state = CW_FIRING;
                cw->shots = sim_weapons[cw->weapon].per_volley;
                cw->t = 0; cw->t10 = 0;
                cw->homing = -2;
                break;
            }
    }
}
/* GBL 0x54c86: choose a closing missile's intercept distance once, in
 * metre steps from 25 m up to the distance at the time of the first roll. */
static void ams_mark_intercept(msim *s, msim_shot *shot, int32_t distance, int closing)
{
    if (shot->ams_d < 0) {
        if (distance <= 2500) shot->ams_d = 0;
        else if (closing) {
            if (dos_roll(s, 100) > 75) shot->ams_d = 0;
            else {
                const unsigned steps = (unsigned)(distance - 2500) / 100;
                shot->ams_d = 2500 + (int)dos_roll(s, steps) * 100;
            }
        }
    }
    if (shot->ams_d > 0 && distance <= shot->ams_d) shot->prox = 1;
}

/* Each AMS burst emits its effects and runs the intercept pass (0x54bb0).
 * The projectile update handles the intercept flag as it handles proximity. */
static void ams_burst(void *context, const combat_unit *unit, const combat_weapon *weapon)
{
    msim *s = context;
    const int owner = unit == &s->player_unit ? -1 : (int)(unit - s->units);
    float c[3];
    count_round(s, owner);
    unit_centre(s, owner, c);
    for (int q = 0; q < s->shot_count; q++) {
        msim_shot *sh = &s->shots[q];
        int32_t d;
        const int threat = ams_threat(s, owner, c, sh, &d);
        if (!threat) continue;
        const int was_prox = sh->prox;
        ams_mark_intercept(s, sh, d, threat == 2);
        if (sh->prox && !was_prox && getenv("MW2_AMS_TRACE"))   /* TEST ONLY */
            fprintf(stderr, "ams %.2f unit %d intercepts shot %u (w %d owner %d homing %d) at %d cm\n",
                    s->now / 1000.0, owner, sh->id, sh->weapon, sh->owner, sh->homing, d);
    }
    if (s->on_shot) { s->shot_loc = weapon->location; s->on_shot(s->shot_user, weapon->weapon, owner, 1, c[0], c[2]); }
    const mech3d *m = owner < 0 ? (s->pl_mech_ok ? &s->pl_mech : NULL) : &s->actors[owner].mech;
    const float origin[3] = {c[0], unit->y, c[2]};
    const float heading = owner < 0 ? s->player_facing : s->actors[owner].mech.heading;
    float mount[3];
    if (m && mech3d_mount_world(m, weapon->mount_slot, origin, heading, mount) == 0 && !(owner < 0 && s->no_player_muzzle))
        muzzle(s, weapon->weapon, mount, m, weapon->mount_slot, heading);
}
int msim_toggle_ams(msim *s)
{
    int k, r = 0;
    for (k = 0; k < s->player_unit.weapon_count; k++) {
        combat_weapon *cw = &s->player_unit.weapons[k];
        if (!combat_weapon_is_ams(cw->weapon)) continue;
        if (cw->state == CW_OFF) { cw->state = CW_READY; r = 1; }
        else if (cw->state == CW_READY) { cw->state = CW_OFF; r = 2; }
    }
    return r;
}
/* GBL 0x54160: the selected weapon guided (+0x28) and the target a unit whose NARC beacon bit is set: locked at once
 * (+0x44 |= 0x80c0, the timer 0) - no range or aim window */
static int gbl_narc_lock(const msim *s, int wid, int target)
{
    if (wid < 0 || !msim_weapon_guided(wid) || target < -1 || target >= s->actor_count || MSIM_IS_THING(target)) return 0;
    if (target == -1) return s->player_unit.narc && !s->player_unit.destroyed;
    return s->armed[target] && s->units[target].narc && !s->units[target].destroyed;
}

/* GBL 0x25680 counts a death in the destroyed / killed-by-the-player counters only for a unit whose object flag word
 * +0x14 has 0x1400 (the test (+0x15 & 0x14), 0x256f6 / 0x25763): that word is the GPS chunk's +0x1a (0x509c9), never
 * changed in those bits at run time. Every GBL scene's unit has 0x400 (147) or 0xc00 (25); in the PRJ's missions 0x400
 * (590), 0xc00 (5), 0x1400 (11: RUST, WHIT) and 0 (2: CYAN's doors - not counted). The wingman counters +0x34 / +0x36
 * have no such test */
static int car_counted(const world_actor *ac) { return (ac->unit_flags & 0x1400u) != 0; }
static void car_inc(msim *s, int off)
{
    unsigned v = (unsigned)(s->career[off] | s->career[off + 1] << 8) + 1;
    s->career[off] = (uint8_t)v; s->career[off + 1] = (uint8_t)(v >> 8);
}
int msim_write_career(const msim *s, const char *path)
{
    FILE *f = fopen(path, "wb");
    uint8_t b[80];
    if (!f) return -1;
    memcpy(b, s->career, sizeof b);
    /* the player's end state +0x1d (DAT_000b6f9d): 1 from the start (0x15b14); GBL 0x25680 at the player's death: 2 ejected
     * (state 5, a breathable atmosphere), 4 destroyed - outright, or an ejection a hostile atmosphere aborted. The
     * debriefing plays "deathmov" on a failure with 4 and not 2 (MW2SHELL 0x25a0b). The port had written 1 for a
     * destroyed player (the 3Dfx DLL's meaning of 4 was only the aborted ejection) */
    b[0x1d] = s->player_unit.ejected == 1 ? 2 : (s->player_unit.ejected == 2 || s->player_unit.destroyed) ? 4 : 1;
    fwrite(b, 1, sizeof b, f);
    fclose(f);
    return 0;
}

static int order_attacks_player(const msim *s, int i)
{
    int cur = s->actors[i].table < s->logic.table_count ? s->logic.current[s->actors[i].table] : -1;
    const mtbl_node *n;
    if (cur < 0) return 0;
    n = &s->logic.tables[s->actors[i].table].nodes[cur];
    return (n->kind == MTBL_K_DESTROY1 || n->kind == MTBL_K_DESTROY2) && msim_is_player_rec(s, n->target);
}

/* world part q is the intact object of a destroyed thing: its object entry carries 0x200 (0x10025180: +0xc |= 0xa00),
 * which 0x10025310 (DOS 0x362d0) never brings back - only hidden entries WITHOUT 0x200 are created again under a
 * shown parent */
static int part_destroyed(const msim *s, int q)
{
    int b;
    for (b = 0; b < s->bld_count; b++) if (s->bld[b].intact == q && s->bld[b].hp <= 0) return 1;
    return 0;
}

/* the swap of a destroyed object (engine 0x10025180): its thing is flagged destroyed (+0 |= 4, what the objective
 * nodes test, 0x10009a50), the intact object and its children hidden, the destroyed variant shown */
static void building_swap(msim *s, int b)
{
    struct msim_building *bd = &s->bld[b];
    mech3d_part *pi, *pd;
    bd->hp = 0;
    pi = (mech3d_part *)&s->world->parts[bd->intact];
    pd = bd->destroyed >= 0 ? (mech3d_part *)&s->world->parts[bd->destroyed] : NULL;
    /* a carried object (path task): its tasks end, and the destroyed variant takes its current world matrix
     * (0x10025180: 0x1000fce0 -> 0x1000fcc0) - placed before its debris children are launched below */
    if (s->paths) world3d_paths_destroyed(s->paths, (mech3d *)s->world, bd->intact, bd->destroyed);
    pi->hidden = 1;
    {   /* the intact object's own children go with it (0x10025310) */
        int q, changed = 1;
        while (changed) {
            changed = 0;
            for (q = 0; q < s->world->part_count; q++) {
                mech3d_part *c = (mech3d_part *)&s->world->parts[q];
                int j;
                if (c->hidden || c->parent_obj < 0 || strcmp(c->rec, pi->rec) != 0) continue;
                for (j = 0; j < s->world->part_count; j++)
                    if (s->world->parts[j].obj_index == c->parent_obj && strcmp(s->world->parts[j].rec, c->rec) == 0) {
                        if (s->world->parts[j].hidden && s->world->parts[j].gt_debris != 2 && (j == bd->intact || &s->world->parts[j] != pd)) {
                            if (j == bd->intact || s->world->parts[j].hidden) { c->hidden = 1; changed = 1; }
                        }
                        break;
                    }
            }
        }
    }
    if (pd) {   /* the destroyed variant appears (0x10025450) with its children (0x10025310): GT 0x8000 ones fly off as debris -
                 * only with CHUNKY EXPLOSIONS on and room in the 128-piece pool (0x100254ad) - the rest just show */
        int q, changed = 1;
        int32_t now = (int32_t)((int64_t)s->now * 182 / 1000);
        pd->hidden = 0;
        if (s->clist_seq && bd->destroyed < s->clist_seq_n) s->clist_seq[bd->destroyed] = ++s->clist_next;   /* created now: the
                                                                         * head of the collision list (0x10025450 -> 0x1000dc60) */
        while (changed) {
            changed = 0;
            for (q = 0; q < s->world->part_count; q++) {
                mech3d_part *c = (mech3d_part *)&s->world->parts[q];
                int j, parent_shown = 0;
                if (!c->hidden || c->parent_obj < 0 || strcmp(c->rec, pd->rec) != 0 || c->gt_debris == 2 || (c->sparse && world3d_density_low)) continue;
                /* 0x10025310: an entry flagged 0x200 - a destroyed thing's intact object, this one too - stays gone,
                 * even under a parent still standing (ORANARE1's pump-station tanks S_BPUMPE hang on S_BPUMPB) */
                if (part_destroyed(s, q)) continue;
                for (j = 0; j < s->world->part_count; j++)
                    if (s->world->parts[j].obj_index == c->parent_obj && strcmp(s->world->parts[j].rec, c->rec) == 0) {
                        parent_shown = !s->world->parts[j].hidden || s->world->parts[j].gt_debris == 2;
                        break;
                    }
                if (!parent_shown || j == bd->intact) continue;
                if (c->gt_debris) {
                    c->gt_debris = 2;   /* spent: launched (or dropped) once */
                    if (s->chunky && s->debris_count < MSIM_MAX_DEBRIS && c->model.object_count > 0)
                        detach_part(s, c, 3, -2, q, 0, now);
                } else {
                    c->hidden = 0;
                    if (s->clist_seq && q < s->clist_seq_n) s->clist_seq[q] = ++s->clist_next;
                }
                changed = 1;
            }
        }
    }
}

/* engine 0x10046c20: hit points minus the damage; at 0 an explosion at the object (0x10045c30) and the swap to its
 * destroyed variant (0x10046a90 -> 0x10025290 -> 0x10025180). The swap marks the object entry destroyed (+0xc |= 0x200)
 * and 0x10025310 then runs 0x10025180 on every object whose PARENT entry carries 0x200: a structure placed as the child
 * of another (YELLARE6: the chemical plant's Exhaust-Transferal, Exhaust-Piping and Coolant-Piping hang on the
 * Processor) is destroyed with it - its thing flagged destroyed (no explosion, no hit points taken, no kill credit),
 * its destroyed variant shown. Objects without a thing only hide (0x800). */
static void building_damage(msim *s, int b, float dmg, int owner, const float at[3])
{
    struct msim_building *bd = &s->bld[b];
    mech3d_part *pi;
    char line[96];
    if (getenv("MW2_DAMAGE_LOG"))   /* TEST ONLY: who damages which structure */
        printf("damage structure %s by %s %.3f\n", bd->name, owner < 0 ? (owner == -1 ? "player" : "none") : s->actors[owner].group, (double)dmg);
    int changed = 1;
    (void)owner;
    if (bd->hp <= 0) return;
    const int volatile_thing = (bd->type & 0xf0) == 0xb0;
    /* GBL 0x52d41 destroys volatile structures on any hit. */
    bd->hp = volatile_thing ? 0 : bd->hp - (int)dmg;
    if (getenv("MW2_BLD_TRACE")) fprintf(stderr, "bld hit %s (%s) %.1f -> hp %d at %.0f,%.0f,%.0f by %d\n", bd->name, bd->sub, (double)dmg, bd->hp, at ? (double)at[0] : 0.0, at ? (double)at[1] : 0.0, at ? (double)at[2] : 0.0, owner);
    if (bd->hp > 0) return;
    building_swap(s, b);
    pi = (mech3d_part *)&s->world->parts[bd->intact];
    while (changed) {   /* 0x10025310: children of destroyed entries */
        int c;
        changed = 0;
        for (c = 0; c < s->bld_count; c++) {
            const mech3d_part *ci = &s->world->parts[s->bld[c].intact];
            int p;
            if (s->bld[c].hp <= 0 || ci->parent_obj < 0) continue;
            for (p = 0; p < s->bld_count; p++) {
                const mech3d_part *pp = &s->world->parts[s->bld[p].intact];
                if (p == c || s->bld[p].hp > 0 || pp->obj_index != ci->parent_obj || strcmp(pp->rec, ci->rec) != 0) continue;
                building_swap(s, c);
                snprintf(line, sizeof line, "%6.1fs %s (%s) destroyed with %s", s->now / 1000.0, s->bld[c].name, s->bld[c].sub, s->bld[p].sub);
                if (s->log) s->log(s->log_user, line);
                changed = 1;
                break;
            }
        }
    }
    {   /* at the impact point (0x10046c20): class 0xb0 things one explosion 0x0d, everything else effect 3 and a debris
         * chunk (0x20b -> 0x10045d00 case 0xb -> 0x10046d40) */
        float p[3] = {at ? at[0] : (float)pi->pos[0], at ? at[1] : (float)pi->pos[1] + 200.0f, at ? at[2] : (float)pi->pos[2]};
        if (volatile_thing) effect(s, 0x0d, p, 0);   /* a damaging type: area damage round it (0x10046490) */
        else { effect(s, 3, p, 1); spawn_debris(s, 4, p); }   /* 0x20b: (0x200 >> 8) & 2 -> four chunks */
    }
    s->buildings_destroyed++;
    s->world_dirty = 1;
    s->world_rebuild = 1;                        /* the collision surfaces without it: rebuilt once per step */
    snprintf(line, sizeof line, "%6.1fs %s (%s) destroyed", s->now / 1000.0, bd->name, bd->sub);
    if (s->log) s->log(s->log_user, line);
    if (getenv("MW2_BLD_TRACE")) {   /* TEST ONLY: what of the record stands after the swap (model/OBJ index) */
        int q;
        fprintf(stderr, "bld shown %s after %d:", pi->rec, b);
        for (q = 0; q < s->world->part_count; q++)
            if (!s->world->parts[q].hidden && strcmp(s->world->parts[q].rec, pi->rec) == 0) fprintf(stderr, " %s/%d", s->world->parts[q].model_name, s->world->parts[q].obj_index);
        fprintf(stderr, "\n");
    }
}

int msim_aim_thing(const msim *s, float yaw_deg, float cone_deg, float *distance)
{
    int b, best = -1;
    float bd = 1e30f;
    for (b = 0; b < s->bld_count; b++) {
        const struct msim_building *g = &s->bld[b];
        float cx = (g->mn[0] + g->mx[0]) * 0.5f - s->player[0], cz = (g->mn[2] + g->mx[2]) * 0.5f - s->player[2];
        float d = sqrtf(cx * cx + cz * cz), off = atan2f(cx, cz) * 180.0f / 3.14159265f - yaw_deg;
        if (g->hp <= 0 || (s->world && s->world->parts[g->intact].hidden)) continue;
        while (off > 180) off -= 360;
        while (off < -180) off += 360;
        if (fabsf(off) > cone_deg || d > 182000.0f) continue;
        if (d < bd) { bd = d; best = b; }
    }
    if (distance) *distance = bd;
    return best;
}

/* DOS MW2.EXE: at the load every thing record's +0x10 = its object's model +0x40 (0x4fd5f..0x4fdad: thing +4 -> 0x36790
 * -> +0x6c -> +0x40), the model's bounding radius from 0x37f60: the centre of the vertex box ((min + max) >> 1, integers),
 * the farthest vertex from it, its square root truncated (0x38086 fsqrt, 0x5c3c2 frndint with RC = chop, fistpl) - of the
 * vertices as loaded (OBJ scale applied, 0x4fef0); cm */
static int thing_model_radius(const mech3d_part *p)
{
    const wtb_object *o;
    int32_t mn[3], mx[3], c[3];
    double best = 0;
    int v, j;
    if (p->model.object_count < 1 || p->model.objects[0].vert_count < 1) return 0;
    o = &p->model.objects[0];
    mn[0] = mx[0] = o->verts[0].x; mn[1] = mx[1] = o->verts[0].y; mn[2] = mx[2] = o->verts[0].z;
    for (v = 1; v < o->vert_count; v++) {
        const int32_t q[3] = {o->verts[v].x, o->verts[v].y, o->verts[v].z};
        for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
    }
    for (j = 0; j < 3; j++) c[j] = (mn[j] + mx[j]) >> 1;
    for (v = 0; v < o->vert_count; v++) {
        double dx = (double)(o->verts[v].x - c[0]), dy = (double)(o->verts[v].y - c[1]), dz = (double)(o->verts[v].z - c[2]);
        if (dx * dx + dy * dy + dz * dz > best) best = dx * dx + dy * dy + dz * dz;
    }
    return (int)sqrt(best);
}

int msim_inspect(msim *s, int actor, int thing)
{
    float dx, dz, r;
    /* engine 0x1001d510 (DOS 0x2a7xx): the horizontal distance (+0xc0, 0x1001d970) against the radius + 200 m; 1 inspected,
     * 2 out of range, 3 inspected before */
    if (actor >= 0 && actor < s->actor_count) {
        if (!s->inspected) return 0;
        if (s->inspected[actor]) return 3;                                 /* inspected before (DAT_1024c8ac = 3) */
        dx = (float)s->actors[actor].mech.origin[0] - s->player[0]; dz = (float)s->actors[actor].mech.origin[2] - s->player[2];
        r = (s->radius ? s->radius[actor] : 450.0f) + 20000.0f;           /* the unit's radius +0xe8 (MGEO int[6]) + 200 m (0x102474d0) */
        if (dx * dx + dz * dz >= r * r) return 2;                          /* inspected only while distance < radius + 200 m */
        s->inspected[actor] = 1;
        return 1;
    }
    if (thing >= 0 && thing < s->bld_count) {
        struct msim_building *g = &s->bld[thing];
        if (g->inspected) return 3;
        dx = (g->mn[0] + g->mx[0]) * 0.5f - s->player[0]; dz = (g->mn[2] + g->mx[2]) * 0.5f - s->player[2];
        r = 20000.0f;   /* the thing record's +0x10 + 200 m: the 3Dfx DLL never sets +0x10 (0; the loader 0x1003eb5c and the clear
                         * 0x10018920 leave it), so 200 m from its point; DOS sets it to the model's bounding radius (0x4fdad) */
        if (s->world && g->intact >= 0 && g->intact < s->world->part_count)
            r += (float)thing_model_radius(&s->world->parts[g->intact]);   /* DOS 0x2a8d2: +0x10 + 0x4e20 against +0xc0 */
        if (getenv("MW2_STATE_DUMP")) printf("INSPECT_THING d=%.0f r=%.0f\n", (double)sqrtf(dx * dx + dz * dz), (double)r);   /* TEST hook (tests/sequences) */
        if (dx * dx + dz * dz >= r * r) return 2;   /* DOS 0x2a8e3: out of range when radius + 200 m <= the distance */
        g->inspected = 1;
        return 1;
    }
    return 0;
}

void msim_damage_building(msim *s, int b, float dmg) { float p[3] = {0, 0, 0}; if (b >= 0 && b < s->bld_count) building_damage(s, b, dmg, -1, p); }

/* a 50 m sidestep (0x10020ac0 -> 0x100204e0 probes, 0x100103e0): clear when the probe hits nothing - world or unit */
static int probe_engine(const msim *s, int self, const float p0[3], const float p1[3], int *climb, float *ox, float *oz);
static int probe_engine_ex(const msim *s, int self, const float p0[3], const float p1[3], int dos, int *climb, float *ox, float *oz);
struct side_ctx { const msim *s; int i; };
static int side_free(void *ctx, int side)
{
    const struct side_ctx *c = ctx;
    const world_actor *ac = &c->s->actors[c->i];
    float h = (ac->mech.heading + 90.0f * (float)side) * 3.14159265f / 180.0f, ox, oz;
    float yc = msim_unit_centre_y(c->s, c->i);
    float p0[3] = {(float)ac->mech.origin[0], yc, (float)ac->mech.origin[2]}, p1[3] = {p0[0] + sinf(h) * 5000.0f, yc, p0[2] + cosf(h) * 5000.0f};
    int climb;
    return !probe_engine_ex(c->s, c->i, p0, p1, 1, &climb, &ox, &oz);
}
static void missile_warning(msim *s, int t, int shooter)
{
    ai_view v;
    struct side_ctx c;
    if (!s->minds || !s->ai_ok || t < 0 || t >= s->actor_count || !s->armed[t] || s->units[t].destroyed) return;
    memset(&v, 0, sizeof v);
    v.can_jump = s->units[t].jets > 0 && !s->units[t].no_jump && s->units[t].jet_fuel > 5.0f;
    v.heat = s->units[t].heat;
    v.pilot_level = s->actors[t].ai_level > 0 ? s->actors[t].ai_level : 1;
    c.s = s; c.i = t;
    {
        float rel = 0.0f;
        if (shooter >= 0 && shooter < s->actor_count) {
            float dx = (float)(s->actors[shooter].mech.origin[0] - s->actors[t].mech.origin[0]);
            float dz = (float)(s->actors[shooter].mech.origin[2] - s->actors[t].mech.origin[2]);
            rel = wrap180(atan2f(dx, dz) * 180.0f / 3.14159265f - s->actors[t].mech.heading);
        }
        ai_missile_warning_gbl(&s->minds[t], &v, rel, side_free, &c, dos_roll, s);
    }
}

/* GBL 0x53458 and 0x54089 warn the intended target as a volley starts. */
static void ai_volley_warnings(msim *s, int actor, uint32_t started)
{
    /* 0x2e750 checks the shooter's pilot flags, then rolls before it
     * checks the weapon kind or the target of the volley. */
    if (s->actors[actor].ai_level > 2) return;
    float x, z, y, heading, height;
    int target = -2;
    const int has_target = pick_enemy(s, actor, &x, &z, &y, &heading, &height, &target) && target >= 0;
    const combat_unit *unit = &s->units[actor];
    /* 0x54030 starts at the next weapon in the selected group, wrapping
     * back to the selected slot. */
    for (int k = 1; k <= unit->weapon_count; k++) {
        const int slot = (unit->ai_sel + k) % unit->weapon_count;
        const int weapon = unit->weapons[slot].weapon;
        if ((started & (1u << slot)) && dos_roll(s, 3) != 0 &&
            has_target && (msim_weapon_guided(weapon) || weapon == 0x15))
            missile_warning(s, target, actor);
    }
}

static int shot_objects(msim *s, const float o[3], const float dv[3], float *tb, int *part, int projectile_step, float contact[3]);
static int shot_thing(const msim *s, int part);
/* GBL 0x51873 skips the shooter. Intact wreck pieces stay in the collision
 * list and can take hits until they detach or the wreck breaks apart. */
static void shot_units(msim *s, int owner, const float o[3], const float dv[3], float *tbest,
                       int *unit, int *group, int *node, float impact[3])
{
    int i, g;
    float t;
    for (i = -1; i < s->actor_count; i++) {
        float cx, cz, ex, ez, lx, lz, len2, u, px, pz;
        if (i == owner) continue;
        const mech3d *m = shot_unit_hull(s, i);
        if (!m) continue;
        cx = (float)m->origin[0]; cz = (float)m->origin[2];
        /* Broad-phase limit must include class 2 units larger than the 20 m walker envelope. */
        const float radius = i >= 0 && s->radius && s->actors[i].unit_class == 2
                             ? fmaxf(2000.0f, s->radius[i]) : 2000.0f;
        ex = dv[0]; ez = dv[2]; lx = cx - o[0]; lz = cz - o[2];
        len2 = ex * ex + ez * ez;
        u = len2 > 0 ? (lx * ex + lz * ez) / len2 : 0;
        if (u < 0) u = 0;
        if (u > 1) u = 1;
        px = o[0] + ex * u - cx; pz = o[2] + ez * u - cz;
        if (px * px + pz * pz > radius * radius) continue;
        /* engine 0x100103e0: the pieces' spheres (type 6, no test of their own), the nearest entry; the piece's
         * location (+0x16) takes the damage */
        const unsigned gone = mech3d_fly_mask(i < 0 ? s->player_unit.loc_gone : s->units[i].loc_gone);
        float contact[3];
        int piece = -1;
        const int hit = impact ? projectile_hull_hit(m, o, dv, gone, &t, &g, &piece, contact)
                                        : mech3d_hull_hit((mech3d *)m, o, dv, gone, &t, &g);
        if (hit && t < *tbest) {
            *tbest = t; *unit = i; *group = g;
            if (node) *node = piece;
            if (impact) memcpy(impact, contact, sizeof contact);
        }
    }
}
/* engine 0x10015090 (the fire decision 0x100231a0, AI pilots below level 5): the line from the unit to its target runs
 * against the whole collision list (0x100103e0, the unit itself skipped) - units and world objects together; the
 * nearest object struck must be the target (object +2 bit 0x100 with controller +0xdc bit 0x200: a unit's piece whose
 * owner +0x14 is the target; bit 0x200 with +0xdc bit 0x400: the target thing), anything else holds the fire (return
 * 0); nothing struck, fire. los_blocked covers the world objects; this, a unit nearer than the target */
static int los_unit_first(msim *s, int self, int who, float x0, float y0, float z0, float x1, float y1, float z1)
{
    float o[3] = {x0, y0, z0}, dv[3] = {x1 - x0, y1 - y0, z1 - z0}, t = 1.0f;
    int unit = -2, group = 0;
    shot_units(s, self, o, dv, &t, &unit, &group, NULL, NULL);
    return unit != -2 && unit != who;
}
int msim_test_fire_line(msim *s, int k)   /* TEST ONLY: the fire decision's line test (combat_step) at the player */
{
    float x0, y0, z0, y1;
    if (k < 0 || k >= s->actor_count || !s->armed[k]) return -2;
    x0 = (float)s->actors[k].mech.origin[0]; y0 = s->units[k].y + s->height[k] * 0.7f; z0 = (float)s->actors[k].mech.origin[2];
    y1 = s->player_unit.y + 950.0f * 0.55f;
    if (los_blocked(s, x0, y0, z0, s->player[0], y1, s->player[2], -1)) return -1;
    return !los_unit_first(s, k, -1, x0, y0, z0, s->player[0], y1, s->player[2]);
}
int msim_test_shot(msim *s, const float o[3], const float dv[3], int *unit, int *group, float *t)   /* TEST ONLY */
{
    *t = 2.0f; *unit = -2; *group = 0;
    shot_units(s, -2, o, dv, t, unit, group, NULL, NULL);
    return *unit != -2;
}
static float projectile_axis_step(double velocity, double acceleration, int ticks, double *next_velocity)
{
    /* GBL 0x51728: velocities use signed 16.16 and each frame moves whole centimetres. */
    const int64_t v = (int64_t)(velocity * 65536.0);
    const int64_t change = (int64_t)(acceleration * 65536.0) * ticks;
    *next_velocity = (double)(v + change) / 65536.0;
    return (float)(((v + (change >> 1)) * ticks) >> 16);
}

static int missile_guidance(msim_shot *sh, const float target[3], const double velocity[3], int ticks, int torpedo)
{
    const int64_t to_target[3] = {(int64_t)target[0] - (int64_t)sh->x,
                                  (int64_t)target[1] - (int64_t)sh->y,
                                  (int64_t)target[2] - (int64_t)sh->z};
    const int64_t old_velocity[3] = {(int64_t)(velocity[0] * 65536.0),
                                     (int64_t)(velocity[1] * 65536.0),
                                     (int64_t)(velocity[2] * 65536.0)};
    const int64_t distance = projectile_oct_length(to_target);
    const int64_t speed = projectile_oct_length(old_velocity);
    float *accel[3] = {&sh->ax, &sh->ay, &sh->az};

    if (distance > 0) {
        for (int i = 0; i < 3; i++) {
            int64_t desired = to_target[i] * 65536 / distance;
            const int64_t direction = speed ? old_velocity[i] * 65536 / speed : old_velocity[i];
            desired -= direction;
            if (torpedo) {
                /* 0x51e4f smooths torpedo steering over 728 ticks. */
                const int64_t current = (int64_t)(*accel[i] * 65536.0);
                desired = current + projectile_mul_round(desired - current, (int64_t)ticks * 65536 / 728);
            }
            *accel[i] = (float)desired / 65536.0f;
        }
    }
    return distance <= 100;
}

/* TEST ONLY (MW2_CPA_TRACE): an enemy projectile's closest approach to the player's centre along the segment o -> o + dv */
static void cpa_track(msim *s, msim_shot *sh, const float o[3], const float dv[3])
{
    float c[3] = {s->player[0], s->player_unit.y + s->player_centre_h, s->player[2]}, w[3], L2, u, d2, q[3], fh;
    if (sh->owner < 0 || s->player_unit.destroyed) return;
    w[0] = c[0] - o[0]; w[1] = c[1] - o[1]; w[2] = c[2] - o[2];
    L2 = dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2];
    u = L2 > 0 ? (w[0] * dv[0] + w[1] * dv[1] + w[2] * dv[2]) / L2 : 0;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    q[0] = o[0] + dv[0] * u - c[0]; q[1] = o[1] + dv[1] * u - c[1]; q[2] = o[2] + dv[2] * u - c[2];
    d2 = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
    if (sh->cpa >= 0 && d2 >= sh->cpa) return;
    sh->cpa = d2;
    fh = s->player_facing * 3.14159265f / 180.0f;
    sh->cpa_rel[0] = q[0] * cosf(fh) - q[2] * sinf(fh);
    sh->cpa_rel[1] = q[1] + s->player_centre_h;
    sh->cpa_rel[2] = q[0] * sinf(fh) + q[2] * cosf(fh);
}
/* GBL 0x543d0 / 0x54456: the shared missile-lock acquisition clock. */
static void missile_lock_tick(int *flags, int32_t *timer, int in, int frame_ticks)
{
    *flags &= ~0x80;
    if (in) {
        *flags |= 0x8000;
        if (!(*flags & 0x40)) { *flags |= 0x40; *timer = 364; }
        else if (*timer <= 0) { *timer = 0; *flags |= 0x80; }
        else *timer -= frame_ticks;
    } else {
        *flags &= ~0x8000;
        if (*flags & 0x40) {
            *timer += frame_ticks;
            if (*timer >= 364) *flags &= ~0x40;
        }
    }
}

static int missile_lock_window(int weapon, int32_t x, int32_t y, int32_t z, int32_t yaw, int32_t pitch)
{
    const int64_t near = LOCK_MIN_OF(weapon), far = (int32_t)combat_weapon_range(weapon);
    const uint64_t range2 = (uint64_t)((int64_t)x * x) + (uint64_t)((int64_t)y * y) + (uint64_t)((int64_t)z * z);
    int32_t geometry[4];
    if (range2 <= (uint64_t)(near * near) || range2 > (uint64_t)(far * far)) return 0;
    msim_target_geometry(x, y, z, geometry);
    const int32_t yaw_error = (geometry[0] - yaw) % (360 << 16);
    const int32_t pitch_error = (geometry[1] - pitch) % (360 << 16);
    return (abs(yaw_error) < (16 << 16) || abs(yaw_error) > (344 << 16)) && abs(pitch_error) < (16 << 16);
}

/* GBL 0x54160 checks the selected target's centre and the whole frame clock. */
static void player_missile_lock(msim *s, int frame_ticks)
{
    const int target = s->player_lock_target;
    const int slot = s->player_sel_w;
    const int weapon = slot >= 0 && slot < s->player_unit.weapon_count ? s->player_unit.weapons[slot].weapon : -1;
    float point[3];
    if (s->player_unit.destroyed || !msim_weapon_guided(weapon)) {
        s->player_lock = 0;
        return;
    }
    if (MSIM_IS_THING(target)) {
        if (!thing_point(s, MSIM_THING_OF(target), point)) {
            s->player_lock = 0;
            return;
        }
    } else {
        /* The player's selector uses -1 for no target. The AI uses -1 for the player. */
        if (target < 0 || target >= s->actor_count || !s->armed[target] || s->units[target].destroyed) {
            s->player_lock = 0;
            return;
        }
        if (gbl_narc_lock(s, weapon, target)) {
            s->player_lock |= 0x80c0;
            s->player_lock_ticks = 0;
            return;
        }
        point[0] = (float)s->actors[target].mech.origin[0];
        point[1] = msim_unit_centre_y(s, target);
        point[2] = (float)s->actors[target].mech.origin[2];
    }
    const int in = missile_lock_window(weapon, (int32_t)lrintf(point[0] - s->player[0]),
                                       (int32_t)lrintf(point[1] - msim_unit_centre_y(s, -1)),
                                       (int32_t)lrintf(point[2] - s->player[2]),
                                       (int32_t)lrintf(s->player_aim_yaw * 65536.0f),
                                       (int32_t)lrintf(s->player_aim_pitch * 65536.0f));
    missile_lock_tick(&s->player_lock, &s->player_lock_ticks, in, frame_ticks);
}

static void projectile_step(msim *s, int32_t frame_ticks);

/* GBL 0x2ee1a can set the lock immediately for a guided weapon selected by the AI. */
static int ai_selected_missile_lock(msim *s, int weapon, int skill)
{
    const unsigned fire_skill = (unsigned)(skill > 0 ? skill : 1) + 1;
    return msim_weapon_guided(weapon) && fire_skill <= 4 && dos_roll(s, fire_skill + 1) == 0;
}

/* GBL 0x282b5 uses one MASC timer for all walking controllers.
 * A scheduled roll advances the cursor even if malfunction is refused. */
static int masc_check(msim *s, combat_unit *unit, int32_t tick, int offline)
{
    if (tick - s->masc_checked_at <= 182) return 0;
    s->masc_checked_at = tick;
    if (dos_roll(s, 60) != 12 || s->player_unit.invulnerable || offline) return 0;
    if (!unit->no_heat) {
        const int32_t heat = (int32_t)(unit->heat_mark * 65536.0f);
        const float extra = (float)(heat >> 2) / 65536.0f;
        unit->heat += extra;
        unit->heat_mark += extra;
    }
    s->masc = 0;
    s->masc_failed = 1;
    return 1;
}

static void combat_actor_finish(msim *s, int i, int32_t frame_ticks)
{
    combat_unit *unit = &s->units[i];
    unit_jet_effects(s, i, frame_ticks);
    if (s->masc && !unit->destroyed && s->minds && s->anim_pl && s->actors[i].have_anim) {
        const int key = s->anim_pl[i].key;
        const anim_set *anim = &s->actors[i].anim;
        const int offline = unit->offline || unit->shutdown;
        const int jet_held = !offline && s->minds[i].jet && unit->jet_fuel >= 0.0f;
        if (!jet_held && key >= 0 && key < anim->key_count && (anim->key_flags[key] & 0x10))
            masc_check(s, unit, sim_ticks(s), offline);
    }
    combat_heat_tick(unit, frame_ticks);
    if (s->online_at && unit->restarted) {
        s->online_at[i] = startup_ready_at(s->now, startup_ticks(s));
        unit_startup_sound(s, i);
    }
}

static void combat_actor_step(msim *s, int i, int32_t dt_ms, int32_t frame_ticks)
{
    const float pl_h = 950.0f;
    int w;
    float dx, dz, from[3], to[3], fire_to[3], ex = 0, ez = 0, ey = 0, ef = 0, eh = 0, aim_h;
    int32_t geometry[4];
    int who = -1;
    combat_unit *unit = &s->units[i];
    ai_mind *m = s->minds && s->ai_ok ? &s->minds[i] : NULL;
    /* the AI's trigger (+0x25): cleared by the state's movement (0x100130f0 case 2, 0x10013290), which does not
     * run when a rule fired (0x10011c50) - then it holds */
    if (m && !m->rule_fired) unit->ai_trigger = 0;
    if (!s->armed[i] || unit->destroyed) return;
    const world_actor *actor = &s->actors[i];
    unit->check_weapon_mounts = actor->mech.node_count > 0;
    unit->weapon_mounts = actor->mech.mount_ok | actor->mech.mount_local_ok;
    /* GBL 0x2f284 only changes the power state on the frame the timer expires.
     * The weapon controller runs on the following pass. */
    unit->offline = unit_starting(s, i, s->now - dt_ms) || (s->powered_down && s->powered_down[i]);
    if (dummy_unit(s, i) && actor->unit_class != 3) {
        combat_tick(unit, frame_ticks);
        return;
    }
    from[0] = (float)actor->mech.origin[0];
    from[1] = s->units[i].y + s->height[i] * 0.7f;
    from[2] = (float)actor->mech.origin[2];
    const int has_enemy = pick_enemy(s, i, &ex, &ez, &ey, &ef, &eh, &who);
    if (!has_enemy && m) m->lock = 0;
    const int target_thing = who == -3 && m && (m->node_tgt >> 16) == 4 ? m->node_tgt & 0xffff : -1;
    (void)ef;
    aim_h = who == -1 ? s->player_unit.y + pl_h * 0.55f : ey + eh * 0.55f;   /* (a task's nav point / thing: its point) */
    dx = ex - (float)s->actors[i].mech.origin[0];
    dz = ez - (float)s->actors[i].mech.origin[2];
    /* the fire line's far end (GBL 0x2c2a0: the target's +0xc8..+0xd0 - a unit's centre, as 0x2e450's) */
    fire_to[0] = ex; fire_to[1] = who >= -1 ? msim_unit_centre_y(s, who) : aim_h; fire_to[2] = ez;
    if (has_enemy && m) {
        /* set by the fire decision (0x100231a0) when 0x100232b0 chooses a weapon (it stays selected; ENEMYFIR
         * 0x10023428) and the line to the target is clear (0x10015090). The weapon step fires on the press, one
         * weapon, and moves on at the release (combat_ai_trigger) */
        if (!m->rule_fired) {
            /* a target powered down by its rest / hold node (object +0x14 & 0x10, GBL 0x22ef0 states 10 / 11): DOSBox
             * JESSSCN1 - with JESSENS1 destroyed the allies get "destroy jessens2" and go for the ridge Ravens (they
             * walk back and jump at the cliff) but fire nothing for the 75 s the Ravens are held: no shot in 200
             * frames over 33 s, all four pristine when they power up at 91 s (ref/AE_jm_*, AE_jp30_*, AE_jp42_*,
             * AE_jq_*). The gate's code is not found: 0x2eb60 / 0x2ec90 / 0x2a590 (EBX 0 from 0x2a9f0) do not test
             * it; GBL has an unreferenced 0x22420 that refuses a target with +0x14 & 0x10 (ASSUMED: the rule, as a
             * fire gate only). The start-up after a hold (0x22ef0 -> 0x27b05 states 0 / 1) too: the Ravens are still
             * pristine when "Enemy power-up detected" shows, with the allies next to them through the 6-8 s (ASSUMED
             * from that; a heat-shut-down unit is not gated) */
            if (m->wants_fire && who >= 0 && who < s->actor_count &&
                ((s->powered_down && s->powered_down[who]) || unit_starting(s, who, s->now))) m->wants_fire = 0;
            if (m->wants_fire) {
                msim_target_geometry((int32_t)lrintf(dx), 0, (int32_t)lrintf(dz), geometry);
                /* GBL 0x2ec90 selects and locks before checking the line of fire. */
                const int fw = combat_ai_select(unit, (float)geometry[2], dos_roll, s);
                const int weapon = fw >= 0 ? unit->weapons[fw].weapon : -1;
                if (ai_selected_missile_lock(s, weapon, actor->ai_skill)) m->lock |= 0x80;
                if (msim_weapon_guided(weapon) && who == -1 && s->on_sound) s->on_sound(s->shot_user, 0x6f, NULL);
                unit->lock_target = !(m->lock & 0x80) ? -2 : who >= -1 ? who
                                  : target_thing >= 0 ? MSIM_TGT_THING(target_thing) : -2;
                unit->ai_trigger = fw >= 0 && !fire_line_blocked(s, i, who, target_thing, fire_to);
            }
        }
    } else if (has_enemy && who == -1 && order_attacks_player(s, i) &&
        !los_blocked(s, (float)s->actors[i].mech.origin[0], s->units[i].y + s->height[i] * 0.7f, (float)s->actors[i].mech.origin[2],
                     ex, aim_h, ez, -1) &&
        !los_unit_first(s, i, who, (float)s->actors[i].mech.origin[0], s->units[i].y + s->height[i] * 0.7f, (float)s->actors[i].mech.origin[2],
                        ex, aim_h, ez) &&
        !fire_line_blocked(s, i, -1, -1, fire_to)) {
        int fw;
        /* homing only if locked when triggered (0x100437a0 / 0x100443a0): the volley latches the target in its slot */
        s->units[i].lock_target = !m || !(m->lock & 0x80) ? -2 : who >= -1 ? who
                                : who == -3 && (m->node_tgt >> 16) == 4 ? MSIM_TGT_THING(m->node_tgt & 0xffff) : -2;
        msim_target_geometry((int32_t)lrintf(dx), 0, (int32_t)lrintf(dz), geometry);
        fw = combat_ai_fire(&s->units[i], (float)geometry[2], ms_roll, &s->rng);
        /* 0x10023428: a guided weapon (weapon table +0x18) fired at the player (+0x14e == player | 0x200): ENEMYFIR
         * 0x6f, volume 0x32, not positional (pos NULL) */
        if (fw >= 0 && who == -1 && msim_weapon_guided(s->units[i].weapons[fw].weapon) && s->on_sound) s->on_sound(s->shot_user, 0x6f, NULL);
    }

    /* GBL 0x27b05 / 0x2f0f0 runs this unit's weapon controller
     * after the AI handler writes its input in this frame. */
    if (m) {
        const uint32_t started = combat_ai_trigger(unit);
        if (started) ai_volley_warnings(s, i, started);
    }
    gbl_ams_scan(s, i);
    combat_weapon_tick(unit, frame_ticks);
    if (has_enemy && m && !unit->offline && unit_up(s, i, m)) {   /* GBL 0x27dd5 / 0x2f14b -> 0x54160, the online controller's target. */
        int sw = s->units[i].ai_sel, wid = sw >= 0 && sw < s->units[i].weapon_count ? s->units[i].weapons[sw].weapon : -1;
        /* a node task's target (who -3): a thing (kind 0x400) locks at its object's position (0x1001d2d0 ->
         * 0x100257a0); a nav point (kind 0x100) never does (0x10044560 tests +0xdc & 0x1100) */
        float tq[3], lx = dx, lz = dz, ly = who >= -1 ? msim_unit_centre_y(s, who) : ey;   /* GBL 0x54160: object positions */
        if (target_thing >= 0 && thing_point(s, target_thing, tq)) {
            lx = tq[0] - (float)s->actors[i].mech.origin[0]; lz = tq[2] - (float)s->actors[i].mech.origin[2]; ly = tq[1];
        } else if (who == -3) wid = -1;
        if (!msim_weapon_guided(wid) || !(m->state == AI_TARGET || m->state == AI_ATTACK || (m->state == AI_GODIRECT && m->target)))
            m->lock = 0;
        else if (gbl_narc_lock(s, wid, who)) { m->lock |= 0x80c0; m->lock_ticks = 0; }
        else {
            const int in = missile_lock_window(wid, (int32_t)lrintf(lx), (int32_t)lrintf(ly - msim_unit_centre_y(s, i)),
                                              (int32_t)lrintf(lz),
                                              (int32_t)lrintf((s->actors[i].mech.heading + m->twist) * 65536.0f),
                                              (int32_t)lrintf(m->pitch * 65536.0f));
            missile_lock_tick(&m->lock, &m->lock_ticks, in, frame_ticks);
        }
    }
    int slot = 0;
    while (slot < unit->weapon_count && unit->weapons[slot].pulses_due == 0) slot++;
    if (slot == unit->weapon_count) {
        combat_actor_finish(s, i, frame_ticks);
        return;
    }
    if (!has_enemy) {
        /* GBL 0x535e6 releases rounds from a started volley even
         * after the target is gone. Aim each round with the current pose. */
        const float yaw = actor->mech.heading * 3.14159265f / 180.0f;
        ex = from[0] + sinf(yaw) * 50000.0f;
        ey = from[1];
        ez = from[2] + cosf(yaw) * 50000.0f;
        aim_h = ey;
        dx = ex - from[0];
        dz = ez - from[2];
    }
    {   /* engine 0x100448e0: the shot follows the shooter's aim line (no random scatter): the legs' heading + the
         * LAGGED torso twist (clamped to MGEO) and the lagged pitch, from the aim origin; aimed at the ray's point at
         * the target's distance (no AI programs; with them the aim ray below, per projectile) */
        float lim = s->twist_limit ? s->twist_limit[i] : 90.0f, rel, yaw, pit, d3;
        float tx = ex - from[0], ty = aim_h - from[1], tz = ez - from[2];
        if (m) rel = m->twist;
        else {   /* no AI programs: straight at the target within the twist limit */
            rel = wrap180(atan2f(dx, dz) * 180.0f / 3.14159265f - s->actors[i].mech.heading);
            if (lim < 360.0f) { if (rel > lim) rel = lim; if (rel < -lim) rel = -lim; }
        }
        yaw = (s->actors[i].mech.heading + rel) * 3.14159265f / 180.0f;
        pit = (m ? m->pitch : atan2f(ty, sqrtf(tx * tx + tz * tz)) * 180.0f / 3.14159265f) * 3.14159265f / 180.0f;
        d3 = sqrtf(tx * tx + ty * ty + tz * tz);
        to[0] = from[0] + sinf(yaw) * cosf(pit) * d3; to[1] = from[1] + sinf(pit) * d3; to[2] = from[2] + cosf(yaw) * cosf(pit) * d3;
    }
    {
        int first = 0;
        int hom = -2, mount;
        unsigned effects;
        while ((w = combat_next_projectile_h(&s->units[i], &first, NULL, &hom, &effects, &mount)) >= 0) {
            float o[3] = {(float)s->actors[i].mech.origin[0], s->units[i].y, (float)s->actors[i].mech.origin[2]}, mf[3];
            const float *src = mech3d_mount_world(&s->actors[i].mech, mount, o, s->actors[i].mech.heading, mf) == 0 ? mf : from;
            if (m && s->aim) {
                /* every projectile as it leaves (0x10043cc0 -> 0x10044810, AI units only): the aim ray from the EYE
                 * (unit +0x44, the EYEO node as posed: walk, lagged twist; no torso sway, mech3d.c) along the eye
                 * object's world yaw and the controller's lagged pitch (0x100449d0: +0x20 -> +0x1c replaces the
                 * eye's own pitch) sets the aim range (aim_range_step); the shot heads from its mount for the
                 * point at that range on the ray (0x100448e0) - so it lands where the eye ray meets the target, not
                 * on the target's centre */
                const mech3d *am = &s->actors[i].mech;
                float eye[3], dir[3], ey2, dist, r;
                int hit;
                if (am->eye_ok) {
                    eye[0] = o[0] + am->eye_pos[0] - am->mount_from[0];
                    eye[1] = o[1] + am->eye_pos[1] - am->mount_from[1];
                    eye[2] = o[2] + am->eye_pos[2] - am->mount_from[2];
                    ey2 = aim_eye_yaw(am);
                } else {
                    memcpy(eye, from, sizeof eye);
                    ey2 = am->heading + m->twist;
                }
                aim_direction(ey2, m->pitch, dir);
                hit = aim_ray(s, i, eye, dir, &dist);
                r = aim_range_step(s, &s->aim[i], hit, dist);
                aim_point(eye, dir, (int32_t)r, to);
                if (getenv("MW2_AI_AIM_TRACE"))   /* TEST ONLY */
                    fprintf(stderr, "aiaim %.2f actor %d w %d hit %d dist %.0f range %d conv %.0f eye %.0f %.0f %.0f yaw %.2f body %.2f pitch %.2f\n",
                            s->now / 1000.0, i, w, hit, dist, s->aim[i].range.value, r, eye[0], eye[1], eye[2], ey2,
                            wrap180(am->heading + m->twist), m->pitch);
            }
            msim_shot *shot = spawn_shot_h(s, w, i, src, to, combat_last_age, hom);
            if (shot) shot->first = first;
            if (effects & COMBAT_PULSE_FLASH)
                muzzle(s, w, src, src == mf ? &s->actors[i].mech : NULL, mount, s->actors[i].mech.heading);
            if (s->on_shot) s->on_shot(s->shot_user, w, i, (effects & COMBAT_PULSE_SOUND) != 0, src[0], src[2]);
        }
    }
    combat_actor_finish(s, i, frame_ticks);
}

static void combat_step(msim *s, int32_t prior_time)
{
    int w;
    const int32_t frame_ticks = sim_ticks(s) - s->shot_ticks;

    /* GBL updates the player object tree in 0x24b30 before the ray tests.
     * Its collision pieces use the same gait as the visible mech. */
    if (s->pl_mech_ok) {
        const anim_set *anim = s->pl_shown_ok ? s->pl_shown.pose_anim : NULL;
        const float time = s->pl_shown_ok ? s->pl_shown.pose_t : 0.0f;
        /* The aim scan has advanced the range. GBL 0x2798c solves
         * the arms from the previous eye and pivot with this new range. */
        if (!s->player_unit.destroyed)
            s->pl_mech.gun_pitch = msim_arm_pitch(&s->pl_mech, s->player_aim_pitch, (int32_t)s->player_conv);
        s->pl_mech.origin[0] = (int32_t)s->player[0];
        s->pl_mech.origin[1] = (int32_t)s->player_unit.y;
        s->pl_mech.origin[2] = (int32_t)s->player[2];
        s->pl_mech.heading = s->player_facing;
        s->pl_mech.twist = s->player_twist;
        s->pl_mech.tilt = s->player_aim_pitch * 0.5f;   /* GBL 0x27a50 applies half the aim pitch to the torso. */
        s->pl_mech.pose_off = s->pl_shown_ok ? s->pl_shown.pose_off : NULL;
        mech3d_pose(&s->pl_mech, anim, time);
        mech3d *hull = player_hull(s);
        if (hull != &s->pl_mech) pose_hull(hull, &s->pl_mech);
    }
    /* the fire routine (0x100437a0) runs from the controller only in state 2: not while starting up (states 0 / 1,
     * 0x1001a180 / 0x10021a50) or powered down - a queued volley waits, nothing is triggered */
    if ((float)s->now >= s->player_online_at && !s->player_unit.shutdown) combat_damage_live = 1;
    projectile_step(s, frame_ticks);
    effect_step(s, frame_ticks);
    const int manual_restart = player_power_step(s);
    s->player_unit.offline = manual_restart || ((float)prior_time < s->player_online_at && !getenv("MW2_NO_STARTUP"));
    float d;
    const int e = s->player_target >= 0 ? s->player_target : s->player_aim_free ? -1 : msim_nearest_enemy(s, &d);
    const int tgt_ok = e >= 0 && s->armed[e] && !s->units[e].destroyed;
    const float dx = tgt_ok ? (float)s->actors[e].mech.origin[0] - s->player[0] : 0.0f;
    const float dz = tgt_ok ? (float)s->actors[e].mech.origin[2] - s->player[2] : 0.0f;
    gbl_ams_scan(s, -1);   /* GBL: fn0 of each slot (the AMS's 0x54943) inside the weapon step, before its state */
    s->player_unit.ai_sel = s->player_sel_w;
    s->player_unit.check_weapon_mounts = s->pl_mech_ok || s->pl_shown_ok;
    s->player_unit.weapon_mounts = (s->pl_mech_ok ? s->pl_mech.mount_ok | s->pl_mech.mount_local_ok : 0) |
                                   (s->pl_shown_ok ? s->pl_shown.mount_ok | s->pl_shown.mount_local_ok : 0);
    /* GBL 0x53200 reads the trigger before the slots tick. The missile
     * controller at 0x54160 then updates the lock for the next weapon pass. */
    s->player_unit.lock_target = (s->player_lock & 0x80) ? s->player_lock_target : -2;
    if (s->player_unit.human && s->player_attacks && (tgt_ok || s->player_aim_free))
        combat_trigger_mask(&s->player_unit, sqrtf(dx * dx + dz * dz), s->player_fire_mask ? s->player_fire_mask : UINT32_MAX);
    combat_weapon_tick(&s->player_unit, frame_ticks);
    player_missile_lock(s, frame_ticks);
    if (!s->player_unit.human && s->player_attacks && (tgt_ok || s->player_aim_free)) {
        s->player_unit.lock_target = (s->player_lock & 0x80) ? s->player_lock_target : -2;
        combat_trigger_mask(&s->player_unit, sqrtf(dx * dx + dz * dz), s->player_fire_mask ? s->player_fire_mask : UINT32_MAX);
    }
    /* the player fires at the crosshair target, or with none along the aim line (engine 0x100448e0: shots follow the
     * aim line; the trigger needs no target) */
    if (!s->player_unit.destroyed) {
        if (tgt_ok || s->player_aim_free) {
            float from[3] = {s->player[0], s->player_unit.y + 665.0f, s->player[2]};
            float to[3];
            if (s->player_aim_free) {
                float dir[3];
                aim_direction(s->player_aim_yaw, s->player_aim_pitch, dir);
                if (s->player_eye_ok && !getenv("MW2_AIM_BODY")) memcpy(from, s->player_eye, sizeof from);   /* TEST ONLY: MW2_AIM_BODY the old ray */
                aim_point(from, dir, (int32_t)s->player_conv, to);
            }
            else { to[0] = (float)s->actors[e].mech.origin[0]; to[1] = s->units[e].y + s->height[e] * 0.55f; to[2] = (float)s->actors[e].mech.origin[2]; }
            {
                int first = 0;
                int loc = -1, hom = -2, mount;
                unsigned effects;
                while ((w = combat_next_projectile_h(&s->player_unit, &first, &loc, &hom, &effects, &mount)) >= 0) {
                    float o[3] = {s->player[0], s->player_unit.y, s->player[2]}, mf[3];
                    const mech3d *mount_model = NULL;
                    if (s->pl_mech_ok && mech3d_mount_world(&s->pl_mech, mount, o, s->player_facing, mf) == 0) mount_model = &s->pl_mech;
                    else if (s->pl_shown_ok && mech3d_mount_world(&s->pl_shown, mount, o, s->player_facing, mf) == 0) mount_model = &s->pl_shown;
                    const float *src = mount_model ? mf : from;
                    if (getenv("MW2_MUZZLE_TRACE")) {   /* tests: each player shot's start in the mech's frame (right, up, forward) */
                        float hh = s->player_facing * 3.14159265f / 180.0f, dx2 = src[0] - s->player[0], dz2 = src[2] - s->player[2];
                        fprintf(stderr, "muzzle w %d loc %d slot %d: right %.0f up %.0f fwd %.0f (%s) eye %.0f %.0f %.0f to %.0f %.0f %.0f\n", w, loc, mount, dx2 * cosf(hh) - dz2 * sinf(hh), src[1] - s->player_unit.y, dx2 * sinf(hh) + dz2 * cosf(hh), src == from ? "body" : "mount", from[0], from[1], from[2], to[0], to[1], to[2]);
                    }
                    msim_shot *shot = spawn_shot_h(s, w, -1, src, to, combat_last_age, hom);
                    if (shot) {   /* also save the player's aim line at launch for the replay trace */
                        shot->first = first;
                        memcpy(shot->aim_o, s->player_eye_ok ? s->player_eye : from, sizeof shot->aim_o);
                        aim_direction(s->player_aim_yaw, s->player_aim_pitch, shot->aim_d);
                    }
                    /* (the player's launch at its target warns it in the base engine, 0x10020ac0; GBL never - DOS sets the
                     * shooter's level bits (0x2c970) only for computer-run units, so the player's shots never pass
                     * 0x2e750's first test (DOSBox probe of GBL MW2.EXE, BASSSCN1)) */
                    s->shot_loc = loc;
                    if ((effects & COMBAT_PULSE_FLASH) && !s->no_player_muzzle)
                        muzzle(s, w, src, mount_model, mount, s->player_facing);
                    if (s->on_shot) s->on_shot(s->shot_user, w, -1, (effects & COMBAT_PULSE_SOUND) != 0, src[0], src[2]);
                }
            }
        } else {
            while (combat_next_projectile(&s->player_unit) >= 0) {}
        }
    }
    unit_jet_effects(s, -1, frame_ticks);
    /* GBL 0x282b5 decides the MASC malfunction after the weapon pass
     * and before 0x252b0 integrates the controller's heat for this frame. */
    if (s->masc && s->masc_key && !s->player_jet_held && !s->player_unit.destroyed)
        masc_check(s, &s->player_unit, sim_ticks(s), s->player_unit.offline || s->player_unit.shutdown);
    combat_heat_tick(&s->player_unit, frame_ticks);
    ammo_booms(s);
    /* GBL 0x27b05 starts up again after the heat controller requests a restart. */
    if (!s->player_unit.destroyed && !s->player_unit.shutdown && (s->player_unit.restarted || manual_restart)) {
        const unsigned delay = startup_ticks(s);
        s->player_online_at = startup_ready_at(s->now, delay);
        s->player_unit.seq_ticks = -(float)delay;
        if (s->on_sound) {
            const float pos[3] = {s->player[0], msim_unit_centre_y(s, -1), s->player[2]};
            s->on_sound(s->shot_user, 0xf7, pos);
        }
    }
}

/* GBL 0x51958 compares the projectile's fixed-point bearing with the
 * target's leg heading when deciding rear armour. */
static float projectile_incidence(float heading, double vx, double vz)
{
    const int32_t direction = dos_atan2((int32_t)llrint(vx * 65536.0), (int32_t)llrint(vz * 65536.0));
    int32_t incidence = ((int32_t)lrintf(heading * 65536.0f) - direction) % 0x1680000;
    if (incidence > 0xb40000) incidence -= 0x1680000;
    else if (incidence < -0xb40000) incidence += 0x1680000;
    return (float)incidence / 65536.0f;
}

static void projectile_step(msim *s, int32_t frame_ticks)
{
    /* GBL 0x15e65 moves existing shots before the controllers at 0x15e74
     * can fire again. A new shot keeps its launch position and age until
     * the next frame. */
    int k;
    char line[200];
    const int g_cpa_trace = getenv("MW2_CPA_TRACE") != NULL;
    const int32_t fticks = frame_ticks > 0 ? frame_ticks : 0;
    const char *test_limit = getenv("MW2_TEST_SHOT_MAXT");
    const int max_step = test_limit ? atoi(test_limit) : 0;
    const int nsub = max_step > 0 && fticks > 0 ? 1 + (fticks - 1) / max_step : 1;
    s->shot_ticks += fticks;
    for (k = 0; k < s->shot_count; k++) {
        msim_shot *sh = &s->shots[k];
        const int torpedo = combat_weapon_kind(sh->weapon) == 9;
        float o[3], dv[3], unit_contact[3];
        double next_velocity[3];
        float tbest = INFINITY;
        int hit_unit = -2, hit_group = 0, hit_node = -1, gone = 0;
        for (int sub = 0; sub < nsub && hit_unit == -2; sub++) {
            /* DOS moves once per frame. Only the replay override subdivides it. */
            const int step = (int64_t)fticks * (sub + 1) / nsub - (int64_t)fticks * sub / nsub;
            o[0] = sh->x; o[1] = sh->y; o[2] = sh->z;
            /* 0x51660: age += ticks, life -= ticks before the move (the life is tested after it: 0x516b0 ends it, with no
             * effect, only when the step's segment hit nothing) */
            sh->age += step;
            sh->life -= step;
            dv[0] = projectile_axis_step(sh->vx, sh->ax, step, &next_velocity[0]);
            dv[1] = projectile_axis_step(sh->vy, sh->ay, step, &next_velocity[1]);
            dv[2] = projectile_axis_step(sh->vz, sh->az, step, &next_velocity[2]);
            if (sh->prox) {
                /* 0x10044f60: a projectile flagged by the guidance (+0x38 & 0x8000) skips the collision test and hits its
                 * target where it is (the unit's own object, 0x1000f760: its root part's location) */
                int tg = sh->homing;
                float tq[3];
                if (MSIM_IS_THING(tg) && thing_point(s, MSIM_THING_OF(tg), tq)) {
                    /* a thing (+0x34 == 0x400): its object (0x10025780) takes the hit there - a thing's object (+2 flags
                     * 0x200) the damage (0x10046c20) at the projectile's point */
                    float hp3[3] = {sh->x, sh->y, sh->z};
                    projectile_impact(s, sh->weapon, FX_HIT_STRUCT, hp3);
                    building_damage(s, MSIM_THING_OF(tg), combat_weapon_damage(sh->weapon), sh->owner, hp3);
                    gone = 1;
                    sh->life = 0;
                    break;
                }
                if (!MSIM_IS_THING(tg) && !(tg == -1 ? s->player_unit.destroyed || !s->pl_mech_ok : (tg < 0 || tg >= s->actor_count || !s->armed[tg] || s->units[tg].destroyed))) {
                    const mech3d *tm = tg == -1 ? &s->pl_mech : &s->actors[tg].mech;
                    hit_unit = tg; hit_group = tm->part_count > 0 && tm->parts[0].group > 0 ? tm->parts[0].group : 3; tbest = 0;
                    dv[0] = dv[1] = dv[2] = 0;
                    break;
                }
                if (tg == -2) {
                    /* GBL 0x516b0: the flag (+0x3d & 0x80 - the guidance's 1 m, or an AMS intercept, 0x54bb0) with no target
                     * class: it ends where it is, its effect with no hit flags (the missile's own burst) */
                    float hp3[3] = {sh->x, sh->y, sh->z};
                    projectile_impact(s, sh->weapon, 0, hp3);
                    gone = 1;
                    sh->life = 0;
                    break;
                }
                sh->prox = 0;
            }
            /* 0x516b0: p += (v + a t / 2) t; v += a t (16.16 per tick) */
            if (step > 0) shot_units(s, sh->owner, o, dv, &tbest, &hit_unit, &hit_group, &hit_node, unit_contact);
            float debris_contact[3];
            const int hit_debris = step > 0 ? shot_debris(s, o, dv, &tbest, debris_contact) : -1;
            if (step > 0 && g_cpa_trace) cpa_track(s, sh, o, dv);   /* TEST ONLY */
            if (step > 0 && s->world && s->terrain) {
                /* world objects (engine 0x10044f60 -> 0x100103e0): the NEAREST object of the collision list the step
                 * crosses - the bounding sphere first (0x10029db0), then the type's segment test (0x10010650, table
                 * 0x1024b3a8): 0 / 1 the world box (0x1000d310, a slab test - a pipe or a tank is hit anywhere in its box),
                 * 2 / 7 the faces (0x1000d7b0), 3 / 6 / 8 / 9 nothing more (no entry: 0x100107b0 - the sphere's crossing
                 * is the hit; the GOLD shield dome, the TNJ3 target spheres). A thing's object (+2 flags 0x200) takes the
                 * damage (0x10046c20); any other just stops the shot (0x400: an impact). Hidden objects (destroyed, or
                 * a destroyed object's children) are out of the list (0x10025730) */
                int part = -1;
                float tb = 2.0f, hp3[3];
                if (shot_objects(s, o, dv, &tb, &part, 1, hp3) && tb < tbest) {   /* one list: a world object entered nearer than a
                                                                         * unit's piece wins */
                    hit_unit = -2;
                    /* the hit flags (GBL 0x516b0, the projectile's +9): a unit's object (type 0x100) 1, a thing's (0x200 -
                     * every GT's intact or destroyed object, indestructible ones too) or a projectile's (0x400) 2, any other
                     * object 4 - mapped to the effect by 0x52040 as 0x200 (the structure hit: missiles 0x13 / 0x14, lasers,
                     * bullets and the PPC their own) or 0x400 (the ground's). The port had taken every object as ground */
                    const int sf = part >= 0 && part < s->world->part_count && s->world->parts[part].gt_side > 0 ? FX_HIT_STRUCT : FX_HIT_GROUND;
                    int b2 = shot_thing(s, part);
                    projectile_impact(s, sh->weapon, sf, hp3);
                    if (b2 >= 0) building_damage(s, b2, combat_weapon_damage(sh->weapon), sh->owner, hp3);
                    if (sh->owner == -1 && sh->homing != -2 && getenv("MW2_MISSILE_TRACE"))   /* TEST ONLY: a guided shot's end */
                        fprintf(stderr, "mhit %.3f object %s %.0f %.0f %.0f\n", s->now / 1000.0, s->world->parts[part].model_name, hp3[0], hp3[1], hp3[2]);
                    gone = 1;
                }
                if (gone) break;
            }
            if (hit_debris >= 0) {
                /* Class 0x50 uses its own hit points and the default impact. */
                debris_damage(s, hit_debris, (int32_t)combat_weapon_damage(sh->weapon) * 65536);
                projectile_impact(s, sh->weapon, 0, debris_contact);
                hit_unit = -2;
                gone = 1;
                break;
            }
            if (hit_unit == -2) {
                const double ov[3] = {sh->vx, sh->vy, sh->vz};
                sh->x += dv[0]; sh->y += dv[1]; sh->z += dv[2];
                sh->vx = next_velocity[0]; sh->vy = next_velocity[1]; sh->vz = next_velocity[2];
                if (sh->owner == -1 && getenv("MW2_SHOT_TRACE"))   /* TEST ONLY: the player's projectiles, each step */
                    fprintf(stderr, "shot %u w %d t %.3f age %.0f homing %d p %.0f %.0f %.0f v %.2f %.2f %.2f\n", sh->id, sh->weapon, s->now / 1000.0,
                            sh->age, sh->homing, sh->x, sh->y, sh->z, sh->vx, sh->vy, sh->vz);
                if (sh->homing != -2 && sh->age > 0 && sh->life > 0) {
                    /* guidance (0x10045910, from 0x10044f60 after the move, with the velocity the move used): the
                     * acceleration (+0x14..+0x1c) BECOMES unit(target - p) - unit(v) - no gravity while guided - aimed at
                     * the target OBJECT's position (+0x50..+0x58; DOS 0x50d50 the same). The object's height is NOT the
                     * feet: the move 0x10019310 stores object y (0x10019fad) = ground (+0x74) + controller +0xcc (0x10019db8), the
                     * MGEO int[0] centre height (loader 0x100400b0; the altitude tape 0x100222e0 subtracts it back) - so the
                     * volley steers at the mech's centre (Mad Dog 5 m up), not its feet; within 100 cm (0x102485c4) it is
                     * flagged to hit it next tick. Speed is not held: turning costs speed. A target gone (unit flags 2 /
                     * 4): acceleration 0 and +0x34 = 0 - it flies on straight, gravity no longer applied.
                     * GBL (0x51660 -> 0x516b0 -> 0x51cd0, every projectile with a target class +0x38 and age +0x24 > 0 -
                     * kinds 3 / 4 / 9 / 10 / 12 alike): the same, with both "unit" vectors and the 1 m test on the octagonal
                     * length (4 max + mid + min) / 4 (0x40500); weapons with flags 0x10 (the Torpedo: 10 cm a tick, so the
                     * steering is strong for its speed) ease the acceleration toward it by ticks / 0x2d8 a tick - a locked
                     * torpedo bends down onto a lower target over 1-2 s and overshoots a little (DOSBox BASSSCN1 V_tl /
                     * V_tn); unlocked it keeps the aim line (Torpedo drop 0). Arrow IV (flags 5) and NARC (0x85) steer
                     * as the missiles */
                    int tg = sh->homing;
                    float tq[3];
                    int th = MSIM_IS_THING(tg) && thing_point(s, MSIM_THING_OF(tg), tq);   /* +0x34 == 0x400: 0x100257a0, the
                                                                                             * thing's object position; flag 4 (destroyed) -> lost */
                    if (MSIM_IS_THING(tg) ? !th : tg == -1 ? s->player_unit.destroyed : (tg < 0 || tg >= s->actor_count || !s->armed[tg] || s->units[tg].destroyed)) {
                        sh->homing = -2; sh->ax = sh->ay = sh->az = 0;
                    } else {
                        if (!th) {
                            tq[0] = tg == -1 ? s->player[0] : (float)s->actors[tg].mech.origin[0];
                            tq[1] = msim_unit_centre_y(s, tg);
                            tq[2] = tg == -1 ? s->player[2] : (float)s->actors[tg].mech.origin[2];
                        }
                        if (missile_guidance(sh, tq, ov, step, torpedo)) sh->prox = 1;
                    }
                }
                /* GBL 0x51ac3 checks the ground beneath negative elevations.
                 * Above zero, the preceding segment test handles terrain. */
                if (sh->y < 0.0f) {
                    float gy = msim_ground(s, sh->x, sh->z, sh->y);
                    if (sh->y < gy) {   /* hit the terrain: a ground impact effect */
                        {
                            float gp[3];
                            projectile_ground_contact(o, dv, gy, gp);
                            projectile_impact(s, sh->weapon, FX_HIT_GROUND, gp);
                            if (sh->owner == -1) aim_trace(s, sh, "ground", gp);   /* TEST ONLY */
                            if (sh->owner == -1 && sh->homing != -2 && getenv("MW2_MISSILE_TRACE"))   /* TEST ONLY: a guided shot's end */
                                fprintf(stderr, "mhit %.3f ground %.0f %.0f %.0f\n", s->now / 1000.0, gp[0], gp[1], gp[2]);
                        }
                        sh->life = 0;
                        break;
                    }
                }
                if (sh->life <= 0) break;   /* 0x516b0: life < 1 and nothing struck - it ends, no effect */
            }
        }
        if (hit_unit != -2) {
            combat_unit *tu = hit_unit == -1 ? &s->player_unit : &s->units[hit_unit];
            const float heading = hit_unit == -1 ? s->player_facing : s->actors[hit_unit].mech.heading;
            const float incidence = projectile_incidence(heading, sh->vx, sh->vz);
            int gone_before[8], li;
            int was = tu->destroyed, dealt;
            float hp[3];
            for (int i = 0; i < 3; i++) hp[i] = !sh->prox ? unit_contact[i] : o[i] + dv[i] * tbest;
            memcpy(gone_before, tu->loc_gone, sizeof gone_before);
            if (hit_unit == -1 && getenv("MW2_TEST_PLHIT_GROUP")) hit_group = atoi(getenv("MW2_TEST_PLHIT_GROUP"));   /* TEST ONLY: the location struck */
            if (hit_unit == -1 && getenv("MW2_AI_AIM_TRACE")) {   /* TEST ONLY: where the player was struck (right, up, forward of the player) */
                float hx = hp[0] - s->player[0], hz = hp[2] - s->player[2], fh = s->player_facing * 3.14159265f / 180.0f;
                fprintf(stderr, "plhit %.2f from %d w %d group %d right %.0f up %.0f fwd %.0f\n", s->now / 1000.0, sh->owner, sh->weapon, hit_group,
                        hx * cosf(fh) - hz * sinf(fh), hp[1] - s->player_unit.y, hx * sinf(fh) + hz * cosf(fh));
            }
            dealt = combat_hit(tu, sh->weapon, hit_group, incidence, &s->rng);
            /* GBL 0x51a2c nudges the player's camera along the incoming shot. */
            if (hit_unit == -1) {
                int32_t direction[3];
                for (int i = 0; i < 3; i++)
                    direction[i] = (int32_t)llrint(next_velocity[i] * 65536.0);
                msim_camera_jolt_start(&s->player_jolt, direction, sim_ticks(s));
            }
            {   /* GBL 0x516b0: a projectile with flags 0x80 (NARC) striking a unit sets its beacon bit (+0x20 struct +0x112 |= 1) */
                const sim_weapon_gx *gx = sim_wx(sh->weapon);
                if (gx && (gx->flags & 0x80)) tu->narc = 1;
            }
            (void)gone_before; (void)li;   /* the blown-off parts: blow_offs, each step */
            s->hits++;
            if (hit_unit >= 0) {   /* career counters (MW2CAR.CFG) */
                /* each counter is a triple: enemy, neutral, friendly (engine 0x102441d5 / d7 / d9) */
                int side = s->actors[hit_unit].friendly ? 2 : s->actors[hit_unit].alliance == 2 ? 1 : 0;
                static const int HIT[3] = {0x15, 0x17, 0x19}, KILLED_BY_PLAYER[3] = {0x07, 0x09, 0x0b}, KILLED[3] = {0x1e, 0x20, 0x22};
                if (sh->owner == -1) s->player_victim = hit_unit;   /* 0x10014110 */
                if (sh->owner == -1) car_inc(s, HIT[side]);
                if (s->provoked && !s->actors[hit_unit].friendly) {
                    /* engine 0x10014110: the attacker's record says "attacking <victim>" (state 3, target); the victim's
                     * group sees it through its target choice (0x10012de0 counts enemies attacking a member) and
                     * turns on the attacker - here every armed member of the hit mech's group is provoked for 30 s */
                    int j;
                    /* a port addition (requested): the engine has no such reaction (0x10014110 records attackers only on
                     * the player's record) - off by default (the original); MW2_PROVOKE=1 turns it on */
                    for (j = 0; j < s->actor_count && getenv("MW2_PROVOKE"); j++) {
                        float gx = (float)(s->actors[j].mech.origin[0] - s->actors[hit_unit].mech.origin[0]);
                        float gz = (float)(s->actors[j].mech.origin[2] - s->actors[hit_unit].mech.origin[2]);
                        if (s->armed[j] && !s->units[j].destroyed && !s->actors[j].friendly &&
                            (strcasecmp(s->actors[j].group, s->actors[hit_unit].group) == 0 || gx * gx + gz * gz < 60000.0f * 60000.0f))
                            s->provoked[j] = 30.0f;   /* its group, and any enemy mech within 600 m that saw it (ASSUMED radius) */
                    }
                }
                if (!was && tu->destroyed) {
                    /* GBL 0x25680: a 'Mech (class 1) counts in +0x07 / +0x09 / +0x0b (the player's kill) and +0x1e / +0x20 /
                     * +0x22 (destroyed), any other unit in +0x44 / +0x46 / +0x48 and +0x4a / +0x4c / +0x4e - the
                     * debriefing's "Enemy Vehicles Destroyed" (125 each) and "Enemy Mechs Destroyed" (250; a trial is
                     * won by a 'Mech kill). A unit of the player's star (unit +8 = the player's table +8) lost: +0x34,
                     * +0x36 if it ejected - the debriefing's "Friendly Unit Deaths" (-4000 each); allies of other
                     * tables (JESS's Phantom / Executioner) are not wingmen. The port had counted every unit as a 'Mech
                     * and every friendly as a wingman */
                    static const int KILLED_BY_PLAYER_V[3] = {0x44, 0x46, 0x48}, KILLED_V[3] = {0x4a, 0x4c, 0x4e};
                    int mech = s->actors[hit_unit].unit_class == 1;
                    if (car_counted(&s->actors[hit_unit])) {
                        if (sh->owner == -1) car_inc(s, mech ? KILLED_BY_PLAYER[side] : KILLED_BY_PLAYER_V[side]);
                        car_inc(s, mech ? KILLED[side] : KILLED_V[side]);
                    }
                    if (s->actors[hit_unit].table == 0) car_inc(s, tu->ejected == 1 ? 0x36 : 0x34);
                    if (s->msg_seen) s->msg_seen[hit_unit] |= 4;   /* counted (unit_messages counts the other deaths) */
                }
            }
            {
                /* GBL 0x519ed marks head and torso impacts on the player
                 * before the impact effect chooses its variant. */
                const int ph = hit_unit == -1 && hit_group >= 1 && hit_group <= 4;
                s->fx_player_hit = hit_unit == -1;
                s->fx_follow = hit_node >= 0 ? hit_unit : -2;
                s->fx_follow_node = hit_node;
                float effect_pos[3] = {hp[0], hp[1], hp[2]};
                if (combat_weapon_visual(sh->weapon) == 5) bullet_impact_position(o, dv, effect_pos);
                const int ft = projectile_impact(s, sh->weapon, FX_HIT_UNIT | (ph ? FX_HIT_PLAYER : 0), effect_pos);
                s->fx_follow = -2;
                s->fx_follow_node = -1;
                s->fx_player_hit = 0;
                if (sh->owner == -1) aim_trace(s, sh, "unit", hp);   /* TEST ONLY */
                if (sh->owner == -1 && sh->homing != -2 && getenv("MW2_MISSILE_TRACE"))   /* TEST ONLY: a guided shot's end */
                    fprintf(stderr, "mhit %.3f unit %d group %d prox %d up %.0f\n", s->now / 1000.0, hit_unit, hit_group, tbest == 0,
                            hp[1] - (hit_unit == -1 ? s->player_unit.y : s->units[hit_unit].y));
                if (getenv("MW2_FX_TRACE") && hit_unit == -1) fprintf(stderr, "plfx %.2f group %d type %d\n", s->now / 1000.0, hit_group, ft);   /* TEST ONLY */
            }
            if (s->log) {
                static const char *LOC[9] = {"?", "head", "right torso", "centre torso", "left torso", "right arm", "left arm", "right leg", "left leg"};
                if (hit_unit == -1)
                    snprintf(line, sizeof line, "%6.1fs %s hits the player's %s for %d (player %d left)%s", (double)s->now / 1000.0,
                             s->actors[sh->owner].name, LOC[hit_group], dealt, combat_health(tu), tu->destroyed ? " - PLAYER DESTROYED" : "");
                else
                    snprintf(line, sizeof line, "%6.1fs %s hits %s (%s) %s for %d (%d left)%s", (double)s->now / 1000.0,
                             sh->owner == -1 ? "player" : s->actors[sh->owner].name, s->actors[hit_unit].name, s->actors[hit_unit].group,
                             LOC[hit_group], dealt, combat_health(tu), tu->destroyed ? " - DESTROYED" : "");
                s->log(s->log_user, line);
            }
            gone = 1;
        } else if (sh->life <= 0) {
            gone = 1;
            s->misses++;
            if (getenv("MW2_BLD_TRACE") && sh->owner == -1)
                fprintf(stderr, "miss w %d at %.0f,%.0f,%.0f life %.1f\n", sh->weapon, sh->x, sh->y, sh->z, sh->life);
        }
        if (gone && g_cpa_trace && sh->owner >= 0 && sh->cpa >= 0)   /* TEST ONLY: "cpa t shooter weapon homing hit cm right up fwd" */
            fprintf(stderr, "cpa %.2f %d w %d hom %d hit %d d %.0f r %.0f u %.0f f %.0f\n", s->now / 1000.0, sh->owner, sh->weapon, sh->homing,
                    hit_unit, sh->cpa, sh->cpa_rel[0], sh->cpa_rel[1], sh->cpa_rel[2]);
        if (gone) {
            s->shot_count--;
            memmove(sh, sh + 1, (size_t)(s->shot_count - k) * sizeof *sh);
            k--;
        }
    }
}

int msim_aim_target(const msim *s, float aim_yaw, float cone, float *distance)
{
    int i, best = -1;
    /* a narrow cone (TARGET_AT_RETICLE, 5 degrees) reaches any distance; the wide one (the reticle's on-target test)
     * stops at weapon range */
    float range = cone <= 5.0f ? 1e9f : combat_max_range(&s->player_unit), bestoff = cone;
    for (i = 0; i < s->actor_count; i++) {
        float dx, dz, d, off;
        if (!s->armed[i] || s->units[i].destroyed || s->units[i].weapon_count == 0 || s->actors[i].friendly) continue;
        dx = (float)s->actors[i].mech.origin[0] - s->player[0];
        dz = (float)s->actors[i].mech.origin[2] - s->player[2];
        d = sqrtf(dx * dx + dz * dz);
        if (d > range || d < 1) continue;
        off = fabsf(wrap180(atan2f(dx, dz) * 180.0f / 3.14159265f - aim_yaw));
        if (off <= bestoff) { bestoff = off; best = i; if (distance) *distance = d; }
    }
    return best;
}


/* ---------------- terrain (collision types 0 and 5) ---------------- */
struct cobj; struct cpoly; struct qnode;
typedef struct { float minx, maxx, minz, maxz, top; } box_t;
typedef struct { int *idx; int n, cap; } cell_t;
typedef struct {
    box_t *wall; int nwall;    /* type 1: XZ boxes, no height limit (engine 0x1000d520) */
    float x0, z0, cs; int gw, gh;
    int nsolid;                /* fixed objects of collision types 0, 1, 2, 5, 7 */
    /* Projectile boxes and spheres, indexed by 50 m cell.
     * Polygon surfaces use the collision list. */
    int *obj; float (*obj_box)[6]; float (*obj_sph)[4]; int nobj;
    cell_t *ocell;
    int *thing_of;             /* per world part: the bld entry it is the intact object of, -1 */
    int *stamp; int stamp_now; int nparts;
    /* parts carried / animated by object tasks (`moving`): the same collision list in the engine - each object's collision
     * entry takes its new world matrix whenever the node moves (0x1000fbe0 -> 0x10029c10) - so they block walking,
     * carry the ground (type 0 tops) and the avoidance probes where they are now: part, world box (refreshed each step) */
    int *mov; float (*mov_box)[6]; int nmov;
    /* the engine's collision list (clist_build): entries in the engine's list order (clist_seq), the faces of types 2 / 5 / 7, the type 5
     * quadtrees, the fixed entries per 50 m cell */
    struct cobj *co; int nco;
    struct cpoly *cp; int ncp, capcp;
    struct qnode *qn; int nqn, capqn;
    int *qidx; int nqidx, capqidx;
    cell_t *ccell;
} terrain_t;

static void cell_add(cell_t *c, int v)
{
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 8; c->idx = realloc(c->idx, (size_t)c->cap * sizeof *c->idx); }
    c->idx[c->n++] = v;
}

static void terrain_free(terrain_t *t)
{
    int i;
    if (!t) return;
    for (i = 0; t->ocell && i < t->gw * t->gh; i++) free(t->ocell[i].idx);
    free(t->wall);
    free(t->obj); free(t->obj_box); free(t->obj_sph); free(t->ocell); free(t->thing_of); free(t->stamp);
    for (i = 0; t->ccell && i < t->gw * t->gh; i++) free(t->ccell[i].idx);
    free(t->ccell); free(t->co); free(t->cp); free(t->qn); free(t->qidx);
    free(t->mov); free(t->mov_box); free(t);
}

static void terrain_release(void *t) { terrain_free((terrain_t *)t); }

static void clist_build(terrain_t *t, const mech3d *w, const int *seq, int nseq);
static terrain_t *terrain_build(const mech3d *w, const int *seq, int nseq)
{
    terrain_t *t = calloc(1, sizeof *t);
    int i, k, j, capw = 0;
    float minx = 1e30f, maxx = -1e30f, minz = 1e30f, maxz = -1e30f;
    if (!t) return NULL;
    for (i = 0; i < w->part_count; i++) {
        const mech3d_part *p = &w->parts[i];
        const wtb_object *o;
        float bmn[3] = {1e30f, 1e30f, 1e30f}, bmx[3] = {-1e30f, -1e30f, -1e30f};
        if ((p->coll != 0 && p->coll != 1 && p->coll != 2 && p->coll != 5 && p->coll != 7) || p->model.object_count < 1 || p->hidden || p->moving) continue;
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            float q[3];
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) { if (q[j] < bmn[j]) bmn[j] = q[j]; if (q[j] > bmx[j]) bmx[j] = q[j]; }
        }
        if (bmn[0] > bmx[0]) continue;
        t->nsolid++;   /* counted: the collision list's fixed entries (clist_build) */
        if (p->coll == 1) {   /* engine type 1 (0x1000d520): an XZ box (msim_wall_at, tools) */
            if (t->nwall == capw) { capw = capw ? capw * 2 : 64; t->wall = realloc(t->wall, (size_t)capw * sizeof *t->wall); }
            t->wall[t->nwall].minx = bmn[0]; t->wall[t->nwall].maxx = bmx[0]; t->wall[t->nwall].minz = bmn[2]; t->wall[t->nwall].maxz = bmx[2];
            t->wall[t->nwall].top = bmx[1];
            t->nwall++;
        }
        if (bmn[0] < minx) minx = bmn[0];
        if (bmx[0] > maxx) maxx = bmx[0];
        if (bmn[2] < minz) minz = bmn[2];
        if (bmx[2] > maxz) maxz = bmx[2];
    }
    for (i = 0; i < w->part_count; i++) {   /* the projectiles' objects */
        const mech3d_part *p = &w->parts[i];
        const wtb_object *o;
        float bmn[3] = {1e30f, 1e30f, 1e30f}, bmx[3] = {-1e30f, -1e30f, -1e30f}, c[3], r2 = 0;
        if (p->coll < 0 || p->coll > 9 || p->coll == 2 || p->coll == 4 || p->coll == 5 || p->coll == 7 ||
            p->model.object_count < 1 || p->hidden || p->moving) continue;
        o = &p->model.objects[0];
        if (o->vert_count < 1) continue;
        for (k = 0; k < o->vert_count; k++) {
            float q[3];
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) { if (q[j] < bmn[j]) bmn[j] = q[j]; if (q[j] > bmx[j]) bmx[j] = q[j]; }
        }
        for (j = 0; j < 3; j++) c[j] = (bmn[j] + bmx[j]) * 0.5f;
        for (k = 0; k < o->vert_count; k++) {
            float q[3], d2;
            part_vertex(p, &o->verts[k], q);
            d2 = (q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) + (q[2] - c[2]) * (q[2] - c[2]);
            if (d2 > r2) r2 = d2;
        }
        t->obj = realloc(t->obj, (size_t)(t->nobj + 1) * sizeof *t->obj);
        t->obj_box = realloc(t->obj_box, (size_t)(t->nobj + 1) * sizeof *t->obj_box);
        t->obj_sph = realloc(t->obj_sph, (size_t)(t->nobj + 1) * sizeof *t->obj_sph);
        if (!t->obj || !t->obj_box || !t->obj_sph) { terrain_free(t); return NULL; }
        t->obj[t->nobj] = i;
        for (j = 0; j < 3; j++) { t->obj_box[t->nobj][j] = bmn[j]; t->obj_box[t->nobj][3 + j] = bmx[j]; t->obj_sph[t->nobj][j] = c[j]; }
        t->obj_sph[t->nobj][3] = sqrtf(r2);
        t->nobj++;
        if (bmn[0] < minx) minx = bmn[0];
        if (bmx[0] > maxx) maxx = bmx[0];
        if (bmn[2] < minz) minz = bmn[2];
        if (bmx[2] > maxz) maxz = bmx[2];
    }
    for (i = 0; i < w->part_count; i++) {   /* the moving parts in the collision list (boxes filled by mov_refresh) */
        const mech3d_part *p = &w->parts[i];
        float bmn[3], bmx[3];
        if (!p->moving || p->coll < 0 || p->coll > 9 || p->coll == 4 || p->model.object_count < 1 || p->model.objects[0].vert_count < 1) continue;
        if (!(t->mov = realloc(t->mov, (size_t)(t->nmov + 1) * sizeof *t->mov))
            || !(t->mov_box = realloc(t->mov_box, (size_t)(t->nmov + 1) * sizeof *t->mov_box))) { terrain_free(t); return NULL; }
        t->mov[t->nmov++] = i;
        if (part_box(p, bmn, bmx) == 0) {
            if (bmn[0] < minx) minx = bmn[0];
            if (bmx[0] > maxx) maxx = bmx[0];
            if (bmn[2] < minz) minz = bmn[2];
            if (bmx[2] > maxz) maxz = bmx[2];
        }
    }
    t->nparts = w->part_count;
    if (!t->nwall && !t->nsolid && !t->nobj && !t->nmov) { terrain_free(t); return NULL; }
    t->cs = 5000.0f;
    t->x0 = minx; t->z0 = minz;
    if (!(maxx >= minx) || !(maxz >= minz) || maxx - minx > 4.0e8f || maxz - minz > 4.0e8f) { terrain_free(t); return NULL; }
    t->gw = (int)((maxx - minx) / t->cs) + 1; t->gh = (int)((maxz - minz) / t->cs) + 1;
    if (t->gw > 4096) t->gw = 4096;
    if (t->gh > 4096) t->gh = 4096;
    t->ocell = calloc((size_t)t->gw * (size_t)t->gh, sizeof *t->ocell);
    t->stamp = calloc((size_t)(w->part_count > 0 ? w->part_count : 1), sizeof *t->stamp);
    if (!t->ocell || !t->stamp) { terrain_free(t); return NULL; }
    for (i = 0; i < t->nobj; i++) {   /* each object in the cells its sphere's square covers */
        const float *sp = t->obj_sph[i];
        int cx0 = (int)((sp[0] - sp[3] - t->x0) / t->cs), cx1 = (int)((sp[0] + sp[3] - t->x0) / t->cs);
        int cz0 = (int)((sp[2] - sp[3] - t->z0) / t->cs), cz1 = (int)((sp[2] + sp[3] - t->z0) / t->cs), cx, cz;
        if (cx0 < 0) cx0 = 0;
        if (cz0 < 0) cz0 = 0;
        if (cx1 >= t->gw) cx1 = t->gw - 1;
        if (cz1 >= t->gh) cz1 = t->gh - 1;
        for (cz = cz0; cz <= cz1; cz++)
            for (cx = cx0; cx <= cx1; cx++) cell_add(&t->ocell[cz * t->gw + cx], i);
    }
    clist_build(t, w, seq, nseq);
    return t;
}


/* ---------------- the engine's collision list (0x1024b320): walking, the ground and the AI probes ----------------
 * Every world object of collision type 0-3 or 5-9 is one entry, in the engine's order - the last created first (msim
 * clist_seq: 0x1000db80 / 0x1000dc60 insert at the head) - the moving ones where they are now: a moving object keeps its
 * place, 0x1000fbe0 -> 0x10029c10 only re-centres its sphere (+0x34..0x3c from the matrix) and bumps its version +0x48.
 * Per type (table 0x1024b3a8: point test / segment test / ground): 0 the world box (0x1000d1b0 / 0x1000d310 / its top
 * 0x1000d1f0), 1 the box (0x1000d520 / 0x1000d310 / none), 2 and 7 the faces (0x1000d6b0 / 0x1000d7b0 / none), 4 nothing
 * (0x1000d580 / 0x1000d590), 5 the polygon terrain through a quadtree (0x1000d640 / 0x1000d680 -> 0x1000ccf0 /
 * 0x1000d690 -> 0x1000cf80), 3, 6, 8, 9 the bounding sphere (no entries: 0x100107b0). A face is the polygon with the
 * engine's normal (the stored one negated, 0x10042140; the winding normal negated when there is none) and its first
 * vertex. */
typedef struct cpoly {
    float v[WTB_MAX_POLY_VERTS][3];
    int n, poly;
    float nrm[3], mn[3], mx[3];
    int32_t dn[3];   /* DOS 2.29 normal */
} cpoly_t;
typedef struct qnode { float r[6]; int ch[4]; int np, p0; } qnode_t;   /* r: x0 x1 y0 y1 z0 z1; np > 0: a leaf */
typedef struct cobj { int part, type, moving; float box[6], sph[4], lsph[4]; int p0, np, root; } cobj_t;

/* the engine's normal of polygon pg of part wp (world), 0 when degenerate */
static int eng_poly_normal(const mech3d_part *wp, const wtb_poly *pg, float nw[3])
{
    const wtb_object *o = &wp->model.objects[0];
    int j;
    if (pg->has_normal) {
        wtb_vertex nv;
        float zero[3], one[3];
        memset(&nv, 0, sizeof nv);
        part_vertex(wp, &nv, zero);
        nv.x = (int32_t)lrintf(-pg->normal[0] * 4096.0f); nv.y = (int32_t)lrintf(-pg->normal[1] * 4096.0f); nv.z = (int32_t)lrintf(-pg->normal[2] * 4096.0f);
        part_vertex(wp, &nv, one);
        for (j = 0; j < 3; j++) nw[j] = (one[j] - zero[j]) / 4096.0f;
        return 1;
    } else {
        float A[3], B[3], C[3], u[3], v[3], l;
        part_vertex(wp, &o->verts[pg->idx[0]], A); part_vertex(wp, &o->verts[pg->idx[1]], B); part_vertex(wp, &o->verts[pg->idx[2]], C);
        for (j = 0; j < 3; j++) { u[j] = B[j] - A[j]; v[j] = C[j] - A[j]; }
        nw[0] = -(u[1] * v[2] - u[2] * v[1]); nw[1] = -(u[2] * v[0] - u[0] * v[2]); nw[2] = -(u[0] * v[1] - u[1] * v[0]);
        l = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
        if (l < 1e-6f) return 0;
        for (j = 0; j < 3; j++) nw[j] /= l;
        return 1;
    }
}

/* GBL MW2.EXE 0x3af49: the plane normal of P, Q, C in 2.29 - the cross product (Q - P) x (C - Q) in 64 bits, its magnitudes
 * scaled so that the largest one's top bit is bit 29 (shrd / shl of each value's low word), each divided (<< 13, idiv) by
 * chop(1024 sqrt(((a >> 16)^2 + (b >> 16)^2 + (c >> 16)^2 as 16-bit squares, the sum in 32 bits) >> 20)) (the start-up
 * table 0x3b630) and negated; returns the scale's exponent (0: degenerate, every component -1) */
static int dos_plane_normal(const int32_t P[3], const int32_t Q[3], const int32_t C[3], int32_t out[3])
{
    int64_t v[3];
    uint64_t hi = 0, lo = 0;
    int32_t w[3];
    int k, cl, ret;
    uint32_t sum = 0, s;
    v[0] = (int64_t)(Q[1] - P[1]) * (C[2] - Q[2]) - (int64_t)(C[1] - Q[1]) * (Q[2] - P[2]);
    v[1] = (int64_t)(Q[2] - P[2]) * (C[0] - Q[0]) - (int64_t)(C[2] - Q[2]) * (Q[0] - P[0]);
    v[2] = (int64_t)(Q[0] - P[0]) * (C[1] - Q[1]) - (int64_t)(C[0] - Q[0]) * (Q[1] - P[1]);
    for (k = 0; k < 3; k++) { uint64_t a = (uint64_t)(v[k] < 0 ? -v[k] : v[k]); hi |= a >> 32; lo |= a & 0xffffffffu; }
    if (hi != 0) {   /* 0x3b018: shifted right */
        uint32_t e = (uint32_t)hi; int ax = 0, t = 15;
        if (e & 0xffff0000u) { ax += 16; e >>= 16; }
        if (e & 0xff00u) { ax += 8; e >>= 8; }
        e = (e << 8) & 0xffffu;
        while (t > 0 && !(e >> t)) t--;
        cl = t - 5 + ax;
        for (k = 0; k < 3; k++) w[k] = (int32_t)(uint32_t)((uint64_t)v[k] >> (cl & 31));
        ret = cl + 0x1d;
    } else if (lo == 0) {
        out[0] = out[1] = out[2] = -1;
        return 0;
    } else {   /* 0x3b071: left (or right) to bit 29 */
        uint32_t e = (uint32_t)lo; int ax = 0x18, t = 15;
        if (e & 0xffff0000u) { ax -= 16; e >>= 16; }
        if (e & 0xff00u) { ax -= 8; e >>= 8; }
        e = (e << 8) & 0xffffu;
        while (t > 0 && !(e >> t)) t--;
        cl = 0xd - t + ax;
        if (cl == 0) { for (k = 0; k < 3; k++) w[k] = (int32_t)v[k]; ret = 0x1d; }
        else if (cl > 0) { for (k = 0; k < 3; k++) w[k] = (int32_t)((uint32_t)v[k] << (cl & 31)); ret = 0x1d - cl; }
        else { cl = -cl; for (k = 0; k < 3; k++) w[k] = (int32_t)(uint32_t)((uint64_t)v[k] >> (cl & 31)); ret = cl + 0x1d; }
    }
    for (k = 0; k < 3; k++) { int32_t h16 = (int16_t)(w[k] >> 16); sum += (uint32_t)(h16 * h16); }
    s = (uint32_t)(int)(1024.0 * sqrt((double)((sum >> 20) & 0xfff)));   /* (index past 1023 never reached: < 3 x 2^30 >> 20) */
    for (k = 0; k < 3; k++) out[k] = s ? (int32_t)-(((int64_t)w[k] * 8192) / (int64_t)s) : -1;
    return (int16_t)ret;
}
/* GBL MW2.EXE 0x38b30 (every model's polygons at load, 0x39230): the polygon's normal (+0x14..+0x1c, 2.29) - a triangle's
 * from its corners; a larger polygon's from its longest edge by the octagonal length ((4 max + mid + min) >> 2, the
 * first of equals, walked backward from the edge (last, 0)) and the corner giving the largest exponent (walked backward,
 * done once one exceeds 16); (2^29, 0, 0) when none (fewer than 3 corners, or all edges of length 0). Run under unicorn
 * against the port's (3000 random polygons): identical */
static void dos_poly_normal(const int32_t (*V)[3], int n, int32_t out[3])
{
    int k, best = 0, e, be = -1, a = 0, b = 0;
    out[0] = 0x20000000; out[1] = out[2] = 0;
    if (n < 3) return;
    if (n == 3) { dos_plane_normal(V[0], V[1], V[2], out); return; }
    for (k = n - 1; k >= 0; k--) {
        const int32_t *p = V[k], *q = V[(k + 1) % n];
        int dx = abs(q[0] - p[0]), dy = abs(q[1] - p[1]), dz = abs(q[2] - p[2]), t, l;
        if (dx < dy) { t = dx; dx = dy; dy = t; }
        if (dx < dz) { t = dx; dx = dz; dz = t; }
        l = (dx * 4 + dy + dz) >> 2;
        if (l > best) { best = l; a = k; b = (k + 1) % n; }
    }
    if (best == 0) return;
    for (k = n - 1; k >= 0; k--) {
        int32_t nn[3];
        if (k == a || k == b) continue;
        e = dos_plane_normal(V[a], V[b], V[k], nn);
        if (e > be) { memcpy(out, nn, sizeof nn); be = e; }
        if (e > 16) break;
    }
}

/* a part's polygons as engine faces (world vertices, normal, extent) */
static void cpoly_fill(cpoly_t *c, const mech3d_part *wp, const wtb_poly *pg, const float nrm[3])
{
    int j, a;
    int32_t iv[WTB_MAX_POLY_VERTS][3];
    c->n = pg->n > WTB_MAX_POLY_VERTS ? WTB_MAX_POLY_VERTS : pg->n;
    for (a = 0; a < 3; a++) { c->mn[a] = 3.4e38f; c->mx[a] = -3.4e38f; c->nrm[a] = nrm[a]; }
    for (j = 0; j < c->n; j++) {
        part_vertex(wp, &wp->model.objects[0].verts[pg->idx[j]], c->v[j]);
        for (a = 0; a < 3; a++) { if (c->v[j][a] < c->mn[a]) c->mn[a] = c->v[j][a]; if (c->v[j][a] > c->mx[a]) c->mx[a] = c->v[j][a]; }
        for (a = 0; a < 3; a++) iv[j][a] = (int32_t)lrintf(c->v[j][a]);
    }
    /* the DOS normal from the corners (the original's from the model's own vertices: the same for an unturned object -
     * ASSUMED the world corners for a turned one) */
    dos_poly_normal((const int32_t (*)[3])iv, c->n, c->dn);
}

/* point in polygon on two axes (GBL MW2.EXE 0x1cc50 x / z, 0x1cfb0 y / z, 0x1ce00 x / y; the 3Dfx DLL's 0x10010a90 /
 * 0x100110d0 / 0x10010db0): a vertex on each side of the point on both axes first (else out); then the edges (v[n-1],
 * v[0]), (v[n-2], v[n-1]) .. (v[0], v[1]) whose y range holds y (ends included; an edge starting at y is skipped, so a
 * vertex at y counts once) are classed left / right of the point: the first of each side is noted, a second on the side
 * already seen gives out, one on the other side gives in. A point ON an edge or a corner - the crossing at x, or on a
 * flat edge at y between its ends - is in. The port had the even-odd rule, which leaves a point on the outline out
 * (simdiff seg_poly: 80 of 2000 corner / edge hits) */
static int cpoly_in(const cpoly_t *p, int a, int b, float x, float y)
{
    int k, bits = 0, left = 0, right = 0;
    const float *Q;
    if (p->n < 3) return 0;
    for (k = p->n - 1; k >= 0 && bits != 0xf; k--) {
        bits |= x < p->v[k][a] ? 2 : 1;
        bits |= y < p->v[k][b] ? 8 : 4;
    }
    if (bits != 0xf) return 0;
    Q = p->v[0];
    for (k = p->n - 1; k >= 0; Q = p->v[k], k--) {
        const float *P = p->v[k];
        int side;   /* -1 left, 1 right */
        if (!((y <= P[b] || y <= Q[b]) && (P[b] <= y || Q[b] <= y))) continue;
        if (y == P[b] && P[b] == Q[b]) {
            if (P[a] < x && Q[a] < x) return 0;
            if (P[a] <= x) return 1;
            return x < Q[a] ? 0 : 1;
        }
        if (y == P[b]) continue;
        if (P[a] < x && Q[a] < x) side = -1;
        else if (x < P[a] && x < Q[a]) side = 1;
        else {
            float xi = truncf((Q[a] - P[a]) * (y - P[b]) / (Q[b] - P[b])) + P[a];   /* (the 64-bit idiv truncates) */
            if (xi == x) return 1;
            side = xi < x ? -1 : 1;
        }
        if (side < 0) { if (left) return 0; if (right) return 1; left = 1; }
        else { if (right) return 0; if (left) return 1; right = 1; }
    }
    return 0;
}

/* the quadtree of a type 5 object (0x1000c550 / 0x1000c640): the root is the vertex box and always splits; a child takes
 * the lower half of its parent's x / z range [lo, mid] or the upper [mid + 1, hi] (bits 0 / 1 of its index), exists only
 * when both ranges are non-empty, and is a leaf of the polygons whose extent touches its rectangle (in polygon order,
 * their y range; none: y 0 - 0) unless more than 25 do: then it splits again (y range from its children) */
static int qt_new(terrain_t *t)
{
    if (t->nqn == t->capqn) {
        qnode_t *q = realloc(t->qn, (size_t)(t->capqn ? t->capqn * 2 : 256) * sizeof *q);
        if (!q) return -1;
        t->qn = q; t->capqn = t->capqn ? t->capqn * 2 : 256;
    }
    memset(&t->qn[t->nqn], 0, sizeof t->qn[0]);
    t->qn[t->nqn].ch[0] = t->qn[t->nqn].ch[1] = t->qn[t->nqn].ch[2] = t->qn[t->nqn].ch[3] = -1;
    return t->nqn++;
}
static int qt_child(terrain_t *t, const cobj_t *o, int parent, int b)
{
    float r[6], ylo = 3.4e38f, yhi = -3.4e38f, pr[6];
    int k, cnt = 0, list[25], ni, c;
    memcpy(pr, t->qn[parent].r, sizeof pr);
    if (!(b & 1)) { r[0] = pr[0]; r[1] = (pr[1] + pr[0]) * 0.5f; } else { r[1] = pr[1]; r[0] = (pr[0] + pr[1]) * 0.5f + 1.0f; }
    if (!(b & 2)) { r[4] = pr[4]; r[5] = (pr[5] + pr[4]) * 0.5f; } else { r[5] = pr[5]; r[4] = (pr[4] + pr[5]) * 0.5f + 1.0f; }
    if (!(r[0] < r[1] && r[4] < r[5])) return -1;
    for (k = 0; k < o->np; k++) {
        const cpoly_t *p = &t->cp[o->p0 + k];
        if (!(p->mn[0] <= r[1] && r[0] <= p->mx[0] && p->mn[2] <= r[5] && r[4] <= p->mx[2])) continue;
        if (++cnt > 25) break;
        list[cnt - 1] = k;
        if (p->mn[1] < ylo) ylo = p->mn[1];
        if (p->mx[1] > yhi) yhi = p->mx[1];
    }
    if ((ni = qt_new(t)) < 0) return -1;
    t->qn[ni].r[0] = r[0]; t->qn[ni].r[1] = r[1]; t->qn[ni].r[4] = r[4]; t->qn[ni].r[5] = r[5];
    if (cnt > 25) {
        ylo = 3.4e38f; yhi = -3.4e38f;
        for (c = 0; c < 4; c++) {
            int ch = qt_child(t, o, ni, c);
            t->qn[ni].ch[c] = ch;
            if (ch < 0) continue;
            if (t->qn[ch].r[3] > yhi) yhi = t->qn[ch].r[3];
            if (t->qn[ch].r[2] < ylo) ylo = t->qn[ch].r[2];
        }
        if (ylo == 3.4e38f) ylo = yhi = 0.0f;
        t->qn[ni].r[2] = ylo; t->qn[ni].r[3] = yhi;
        return ni;
    }
    if (cnt == 0) ylo = yhi = 0.0f;
    t->qn[ni].r[2] = ylo; t->qn[ni].r[3] = yhi;
    if (t->nqidx + cnt > t->capqidx) {
        int nc = t->capqidx ? t->capqidx * 2 : 1024, *q;
        while (nc < t->nqidx + cnt) nc *= 2;
        if (!(q = realloc(t->qidx, (size_t)nc * sizeof *q))) return ni;
        t->qidx = q; t->capqidx = nc;
    }
    t->qn[ni].p0 = t->nqidx; t->qn[ni].np = cnt;
    for (k = 0; k < cnt; k++) t->qidx[t->nqidx++] = o->p0 + list[k];
    return ni;
}

static void qt_faces_update(terrain_t *t, const cobj_t *c, const mech3d_part *part)
{
    for (int k = 0; k < c->np; k++) {
        cpoly_t *face = &t->cp[c->p0 + k];
        const wtb_poly *poly = &part->model.objects[0].polys[face->poly];
        float normal[3];
        if (eng_poly_normal(part, poly, normal)) cpoly_fill(face, part, poly, normal);
    }
}

static void clist_build(terrain_t *t, const mech3d *w, const int *seq, int nseq)
{
    int i, k, j;
    t->co = calloc((size_t)(w->part_count > 0 ? w->part_count : 1), sizeof *t->co);
    if (!t->co) return;
    for (i = 0; i < w->part_count; i++) {
        const mech3d_part *p = &w->parts[i];
        const wtb_object *o;
        cobj_t *c;
        float bmn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, bmx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, lmn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, lmx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, r2 = 0, l2 = 0;
        if (p->coll < 0 || p->coll > 9 || p->coll == 4 || p->hidden || p->model.object_count < 1 || p->model.objects[0].vert_count < 1) continue;
        o = &p->model.objects[0];
        c = &t->co[t->nco];
        memset(c, 0, sizeof *c);
        c->part = i; c->type = p->coll; c->moving = p->moving; c->root = -1;
        for (k = 0; k < o->vert_count; k++) {
            float q[3], lq[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) {
                if (q[j] < bmn[j]) bmn[j] = q[j];
                if (q[j] > bmx[j]) bmx[j] = q[j];
                if (lq[j] < lmn[j]) lmn[j] = lq[j];
                if (lq[j] > lmx[j]) lmx[j] = lq[j];
            }
        }
        for (j = 0; j < 3; j++) { c->box[2 * j] = bmn[j]; c->box[2 * j + 1] = bmx[j]; c->sph[j] = (bmn[j] + bmx[j]) * 0.5f; c->lsph[j] = (lmn[j] + lmx[j]) * 0.5f; }
        for (k = 0; k < o->vert_count; k++) {   /* the bounding sphere (+0x34 / +0x40): the box centre, the farthest vertex */
            float q[3], d2 = 0, e2 = 0, lq[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
            part_vertex(p, &o->verts[k], q);
            for (j = 0; j < 3; j++) { d2 += (q[j] - c->sph[j]) * (q[j] - c->sph[j]); e2 += (lq[j] - c->lsph[j]) * (lq[j] - c->lsph[j]); }
            if (d2 > r2) r2 = d2;
            if (e2 > l2) l2 = e2;
        }
        c->sph[3] = sqrtf(r2); c->lsph[3] = sqrtf(l2);
        /* A separate terrain node keeps the model's local quadtree rectangles.
         * GBL 0x1d900 uses those rectangles and tests the current world faces. */
        const int local_tree = c->type == 5 && p->parent_obj != -2;
        mech3d_part local;
        const mech3d_part *tree_part = p;
        if (local_tree) {
            local = *p;
            memset(local.pos, 0, sizeof local.pos);
            local.has_rot = 0;
            local.yaw = 0.0f;
            tree_part = &local;
        }
        if ((!c->moving || c->type == 5) && (c->type == 2 || c->type == 5 || c->type == 7)) {
            c->p0 = t->ncp;
            for (k = 0; k < o->poly_count; k++) {
                const wtb_poly *pg = &o->polys[k];
                float nrm[3];
                if (pg->n < 3 || !eng_poly_normal(tree_part, pg, nrm)) continue;
                if (t->ncp == t->capcp) {
                    cpoly_t *q = realloc(t->cp, (size_t)(t->capcp ? t->capcp * 2 : 1024) * sizeof *q);
                    if (!q) break;
                    t->cp = q; t->capcp = t->capcp ? t->capcp * 2 : 1024;
                }
                cpoly_t *face = &t->cp[t->ncp++];
                face->poly = k;
                cpoly_fill(face, tree_part, pg, nrm);
            }
            c->np = t->ncp - c->p0;
        }
        if (c->type == 5 && (c->root = qt_new(t)) >= 0) {
            const int root = c->root;
            const float *mn = local_tree ? lmn : bmn, *mx = local_tree ? lmx : bmx;
            for (j = 0; j < 3; j++) {
                t->qn[root].r[2 * j] = mn[j];
                t->qn[root].r[2 * j + 1] = mx[j];
            }
            for (j = 0; j < 4; j++) {
                const int child = qt_child(t, c, root, j);
                t->qn[root].ch[j] = child;
            }
            if (local_tree) qt_faces_update(t, c, p);
        }
        t->nco++;
    }
    if (seq && nseq == w->part_count) {   /* list order: the last created first (msim clist_seq; ties keep world order) */
        int a, b;
        for (a = 1; a < t->nco; a++) {
            cobj_t q = t->co[a];
            int sq = seq[q.part];
            for (b = a; b > 0 && seq[t->co[b - 1].part] < sq; b--) t->co[b] = t->co[b - 1];
            t->co[b] = q;
        }
    }
    t->ccell = calloc((size_t)t->gw * (size_t)t->gh, sizeof *t->ccell);
    for (i = 0; t->ccell && i < t->nco; i++) {   /* each fixed entry in the cells its box covers (in list order) */
        const cobj_t *c = &t->co[i];
        int cx0, cx1, cz0, cz1, cx, cz;
        if (c->moving) continue;
        const float *box = c->root >= 0 ? t->qn[c->root].r : c->box;
        cx0 = (int)((box[0] - t->x0) / t->cs); cx1 = (int)((box[1] - t->x0) / t->cs);
        cz0 = (int)((box[4] - t->z0) / t->cs); cz1 = (int)((box[5] - t->z0) / t->cs);
        if (cx0 < 0) cx0 = 0;
        if (cz0 < 0) cz0 = 0;
        if (cx1 >= t->gw) cx1 = t->gw - 1;
        if (cz1 >= t->gh) cz1 = t->gh - 1;
        for (cz = cz0; cz <= cz1; cz++)
            for (cx = cx0; cx <= cx1; cx++) cell_add(&t->ccell[cz * t->gw + cx], i);
    }
}

/* a moving entry where it is now: its world box (terrain_t mov_box) and bounding sphere */
static int cobj_now(const msim *s, const cobj_t *c, float box[6], float sph[4])
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    const mech3d_part *p;
    int k;
    if (!c->moving) { memcpy(box, c->box, sizeof c->box); memcpy(sph, c->sph, sizeof c->sph); return 1; }
    if (!s->world || c->part >= s->world->part_count) return 0;
    p = &s->world->parts[c->part];
    if (p->hidden) return 0;
    for (k = 0; k < t->nmov; k++) if (t->mov[k] == c->part) break;
    if (k == t->nmov || t->mov_box[k][0] < -1e29f) return 0;
    box[0] = t->mov_box[k][0]; box[1] = t->mov_box[k][3]; box[2] = t->mov_box[k][1];
    box[3] = t->mov_box[k][4]; box[4] = t->mov_box[k][2]; box[5] = t->mov_box[k][5];
    {
        wtb_vertex v;
        memset(&v, 0, sizeof v);
        v.x = (int32_t)lrintf(c->lsph[0]); v.y = (int32_t)lrintf(c->lsph[1]); v.z = (int32_t)lrintf(c->lsph[2]);
        part_vertex(p, &v, sph);
        sph[3] = c->lsph[3];
    }
    return 1;
}

static void terrain_next_stamp(terrain_t *t)
{
    if (t->stamp_now == INT_MAX) {
        memset(t->stamp, 0, (size_t)t->nparts * sizeof *t->stamp);
        t->stamp_now = 0;
    }
    t->stamp_now++;
}

/* Fixed entries in the cells crossed by the segment and moving entries, in list order. */
static int clist_near(const msim *s, float x0, float z0, float x1, float z1, int *out, int n)
{
    terrain_t *t = (terrain_t *)s->terrain;
    int cnt = 0, cx0, cx1, cz0, cz1, cx, cz, k, a, b;
    if (!t || !t->co) return 0;
    if (x1 < x0) { float q = x0; x0 = x1; x1 = q; }
    if (z1 < z0) { float q = z0; z0 = z1; z1 = q; }
    terrain_next_stamp(t);
    if (t->ccell) {
        cx0 = (int)floorf((x0 - t->x0) / t->cs); cx1 = (int)floorf((x1 - t->x0) / t->cs);
        cz0 = (int)floorf((z0 - t->z0) / t->cs); cz1 = (int)floorf((z1 - t->z0) / t->cs);
        if (cx0 < 0) cx0 = 0;
        if (cz0 < 0) cz0 = 0;
        if (cx1 >= t->gw) cx1 = t->gw - 1;
        if (cz1 >= t->gh) cz1 = t->gh - 1;
        for (cz = cz0; cz <= cz1; cz++)
            for (cx = cx0; cx <= cx1; cx++) {
                const cell_t *c = &t->ccell[cz * t->gw + cx];
                for (k = 0; k < c->n; k++) {
                    int ci = c->idx[k], pi = t->co[ci].part;
                    if (t->stamp[pi] == t->stamp_now) continue;
                    t->stamp[pi] = t->stamp_now;
                    if (cnt < n) out[cnt++] = ci;
                }
            }
    }
    for (k = 0; k < t->nco; k++)   /* the moving ones, and every sphere (its reach can pass its box) */
        if ((t->co[k].moving || t->co[k].type == 6) && t->stamp[t->co[k].part] != t->stamp_now && cnt < n) {
            t->stamp[t->co[k].part] = t->stamp_now;
            out[cnt++] = k;
        }
    for (a = 1; a < cnt; a++)   /* list order */
        for (b = a; b > 0 && out[b - 1] > out[b]; b--) { int q = out[b]; out[b] = out[b - 1]; out[b - 1] = q; }
    return cnt;
}

/* engine 0x1000cf80 on a type 5 object's quadtree: inside the root rectangle, the first polygon (in polygon order) of
 * the leaf with a normal y above 0 (the float's bits as an int > 0) that holds (x, z) gives the height on its plane through
 * its first vertex (0x1000fff0); none - a hole, or a point in the 1 cm seam between two children - gives 0 */
static int qt_ground(const terrain_t *t, int ni, float x, float z, float *h, const float **nrm)
{
    const qnode_t *q;
    int k;
    if (ni < 0) return 0;
    q = &t->qn[ni];
    if (x < q->r[0] || x > q->r[1] || z < q->r[4] || z > q->r[5]) return 0;
    if (q->np > 0) {
        for (k = 0; k < q->np; k++) {
            const cpoly_t *p = &t->cp[t->qidx[q->p0 + k]];
            /* GBL MW2.EXE 0x1d900: the first leaf polygon whose DOS normal (0x38b30) points up (+0x18 > 0) holding the
             * point; its height 0x1c2e0 -> 0x3ae3a: corner 0's y - (nx (x - x0) + nz (z - z0)) / ny in whole cm (imul / idiv,
             * truncated; the query point rounded - ASSUMED). The stored model normal (the 3D editions' faces) tilted some
             * sloped floors off their corners - GUI1-4 / GUIN's start floor by 22 cm at the 'Mech (DOSBox: the view
             * higher by that) */
            if (p->dn[1] > 0 && cpoly_in(p, 0, 2, x, z)) {
                int64_t q = (int64_t)p->dn[0] * (lrintf(x) - lrintf(p->v[0][0])) + (int64_t)p->dn[2] * (lrintf(z) - lrintf(p->v[0][2]));
                *h = (float)(lrintf(p->v[0][1]) - (int32_t)(q / p->dn[1]));
                *nrm = p->nrm;
                return 1;
            }
        }
        *h = 0.0f; *nrm = NULL;
        return 1;
    }
    for (k = 0; k < 4; k++) if (qt_ground(t, q->ch[k], x, z, h, nrm)) return 1;
    *h = 0.0f; *nrm = NULL;
    return 1;
}

/* ---- segments (0x1000ae00: start, end, end - start, the unit direction, the length) ---- */
typedef struct {
    float p[3], e[3], d[3], u[3], len;
    int projectile_step;
    int32_t walk_dir[3], walk_length;
} eseg_t;
static void eseg_set(eseg_t *g, const float p[3], const float e[3])
{
    int a;
    for (a = 0; a < 3; a++) { g->p[a] = p[a]; g->e[a] = e[a]; g->d[a] = e[a] - p[a]; }
    g->projectile_step = 0;
    g->walk_length = 0;
    g->len = sqrtf(g->d[0] * g->d[0] + g->d[1] * g->d[1] + g->d[2] * g->d[2]);
    for (a = 0; a < 3; a++) g->u[a] = g->len > 0 ? g->d[a] / g->len : 0.0f;
}
static void eseg_len(eseg_t *g, float L)   /* 0x1000b060 / 0x1000b160: the end moved to length L along the direction */
{
    int a;
    g->len = L;
    for (a = 0; a < 3; a++) { g->e[a] = g->p[a] + g->u[a] * L; g->d[a] = g->e[a] - g->p[a]; }
}

/* the slab test (0x1000b230 per axis; 0x1000d310 / 0x1000ccf0): the latest entry (x, then y, then z on a tie), the
 * earliest exit; an entry before the start counts as 0 (a segment starting inside the box hits it at once); the exit
 * no later than the length. *axis: the entry's axis */
static int eseg_slab(const eseg_t *g, const float b[6], float *tin, int *axis)
{
    float tn = -3.4e38f, tx = 3.4e38f;
    int a, ax = 0;
    for (a = 0; a < 3; a++) {
        float lo = b[2 * a], hi = b[2 * a + 1], en, ex;
        if (fabsf(g->u[a]) < 1e-7f) {
            if (g->p[a] < lo || g->p[a] > hi) return 0;
            en = -3.4e38f; ex = 3.4e38f;
        } else {
            en = (lo - g->p[a]) / g->u[a]; ex = (hi - g->p[a]) / g->u[a];
            if (ex < en) { float q = en; en = ex; ex = q; }
        }
        if (a == 0) { tn = en; tx = ex; }
        else { if (tn < en) { tn = en; ax = a; } if (ex < tx) tx = ex; }
    }
    if (tx < tn) return 0;
    if (tn < 0) tn = 0;
    if (g->len < tx) tx = g->len;
    if (tx < tn) return 0;
    *tin = tn; *axis = ax;
    return 1;
}

/* GBL 0x1eeb0 clips a movement ray to a box using its original 16.16 direction. */
static int dos_walk_slab(eseg_t *g, const float box[6], float normal[3])
{
    int32_t enter = INT32_MIN, leave = g->walk_length;
    int side = 0;
    for (int axis = 0; axis < 3; axis++) {
        const int32_t origin = (int32_t)lrintf(g->p[axis]);
        const int32_t lo = (int32_t)lrintf(box[2 * axis]);
        const int32_t hi = (int32_t)lrintf(box[2 * axis + 1]);
        const int32_t direction = g->walk_dir[axis];
        if (!direction || (lo - origin) / direction > INT16_MAX || (lo - origin) / direction < INT16_MIN ||
                          (hi - origin) / direction > INT16_MAX || (hi - origin) / direction < INT16_MIN) {
            if (origin < lo || origin > hi) return 0;
            continue;
        }
        const int32_t first = (int32_t)((int64_t)((direction > 0 ? lo : hi) - origin) * 65536 / direction);
        const int32_t last = (int32_t)((int64_t)((direction > 0 ? hi : lo) - origin) * 65536 / direction);
        if (first > enter) { enter = first; side = axis; }
        if (last < leave) leave = last;
    }
    if (enter < 0) enter = 0;
    if (enter > leave) return 0;
    float contact[3];
    for (int axis = 0; axis < 3; axis++)
        contact[axis] = (float)(lrintf(g->p[axis]) + projectile_mul_round(g->walk_dir[axis], enter));
    eseg_set(g, g->p, contact);
    g->walk_length = enter;
    normal[0] = normal[1] = normal[2] = 0.0f;
    normal[side] = g->d[side] > 0.0f ? -1.0f : 1.0f;
    return 1;
}

/* the length estimate (4 max + mid + min) >> 2 on whole cm (base DOS 0x200d0; GBL's contact test 0x20320 the same) */
static int32_t approx_len3_dos(int32_t a, int32_t b, int32_t c)
{
    int32_t x = a < 0 ? -a : a, y = b < 0 ? -b : b, z = c < 0 ? -c : c, t;
    if (x < y) { t = x; x = y; y = t; }
    if (x < z) { t = x; x = z; z = t; }
    return (x * 4 + y + z) >> 2;
}


static int32_t dos_segment_direction(const int32_t delta[3], int projectile_step, int32_t dir[3])
{
    int32_t length = (int32_t)oct_len((float)delta[0], (float)delta[1], (float)delta[2]);
    if (length <= 0) return 0;
    if (projectile_step && length > 3000) {
        /* GBL 0x517e6 switches to Euclidean normalization for long projectile steps. */
        const double distance = sqrt((double)delta[0] * delta[0] + (double)delta[1] * delta[1] + (double)delta[2] * delta[2]);
        for (int i = 0; i < 3; i++) dir[i] = (int32_t)(delta[i] * (65536.0 / distance));
        return (int32_t)(distance + 0.5);
    }
    for (int i = 0; i < 3; i++) dir[i] = (int32_t)((int64_t)delta[i] * 65536 / length);
    return length;
}

/* GBL 0x3b1d5 returns a piece's bounding-sphere entry in centimetres. The
 * original tests carry out of the last add of the dot product. */
static int32_t dos_sphere_entry(const int32_t start[3], const int32_t delta[3], int32_t length,
                                const int32_t centre[3], int32_t radius)
{
    if (length <= 0 || radius <= 0) return INT32_MAX;
    const int64_t dx = (int64_t)centre[0] - start[0];
    const int64_t dy = (int64_t)centre[1] - start[1];
    const int64_t dz = (int64_t)centre[2] - start[2];
    const int64_t outside = dx * dx + dy * dy + dz * dz - (int64_t)radius * radius;
    if (outside < 0) return 10;
    const int64_t xy = dx * delta[0] + dy * delta[1];
    const int64_t z = dz * delta[2];
    if ((uint64_t)z > UINT64_MAX - (uint64_t)xy) return INT32_MAX;
    const int64_t projected = (xy + z) / length;
    if (projected * projected < outside) return INT32_MAX;
    const int64_t entry = projected > radius ? projected - radius : 0;
    return entry < length ? (int32_t)entry : INT32_MAX;
}

/* GBL 0x1de90 shortens the segment to the queried ground height. */
static void projectile_ground_contact(const float origin[3], const float move[3], float ground, float out[3])
{
    int32_t start[3], delta[3], dir[3];
    for (int i = 0; i < 3; i++) {
        start[i] = (int32_t)lrintf(origin[i]);
        out[i] = origin[i] + move[i];
        delta[i] = (int32_t)lrintf(out[i]) - start[i];
    }
    if (delta[1] == 0) return;
    const int32_t length = dos_segment_direction(delta, 1, dir);
    const int64_t entry = ((int64_t)lrintf(ground) - start[1]) * length / delta[1];
    for (int i = 0; i < 3; i++) out[i] = (float)(start[i] + ((entry * dir[i] + 32768) >> 16));
}

/* GBL 0x51893 / 0x520e8: machine gun effects on units sit 1 m back along
 * the shot in X and Z, at the actual impact height. */
static void bullet_impact_position(const float start[3], const float move[3], float at[3])
{
    int32_t delta[3], dir[3];
    for (int i = 0; i < 3; i++) delta[i] = (int32_t)lrintf(start[i] + move[i]) - (int32_t)lrintf(start[i]);
    if (dos_segment_direction(delta, 1, dir) <= 0) return;
    at[0] -= (float)((100 * dir[0] + 32768) >> 16);
    at[2] -= (float)((100 * dir[2] + 32768) >> 16);
}

/* GBL 0x1c9f0 rounds each term of the plane test separately, then rounds the
 * contact coordinates before testing the projected polygon. */
static int eseg_poly(const cpoly_t *p, eseg_t *g, float n[3])
{
    if (p->n < 3) return 0;
    int32_t start[3], delta[3], dir[3];
    for (int i = 0; i < 3; i++) {
        start[i] = (int32_t)lrintf(g->p[i]);
        delta[i] = (int32_t)lrintf(g->e[i]) - start[i];
    }
    const int walking = g->walk_length > 0;
    const int32_t length = walking ? g->walk_length : dos_segment_direction(delta, g->projectile_step, dir);
    if (walking) memcpy(dir, g->walk_dir, sizeof dir);
    if (length <= 0) return 0;
    int64_t dot = 0, front = 0;
    for (int i = 0; i < 3; i++) {
        const int64_t normal = p->dn[i];
        dot += (normal * dir[i] + (1 << 28)) >> 29;
        front += ((normal * start[i] + (1 << 28)) >> 29) -
                 ((normal * lrintf(p->v[0][i]) + (1 << 28)) >> 29);
    }
    if (dot >= 0 || front <= 0) return 0;
    const int64_t entry = -front * 65536 / dot;
    if (entry <= 0 || entry > length || entry > 32767) return 0;
    float contact[3];
    for (int i = 0; i < 3; i++)
        contact[i] = (float)(start[i] + ((entry * dir[i] + 32768) >> 16));
    const int64_t ax = llabs(p->dn[0]), ay = llabs(p->dn[1]), az = llabs(p->dn[2]);
    const int drop = ay > ax && ay > az ? 1 : ax > az ? 0 : 2;
    const int a = drop == 0 ? 1 : 0;
    const int b = drop == 2 ? 1 : 2;
    cpoly_t face = {.n = p->n};
    for (int i = 0; i < p->n; i++) {
        face.v[i][a] = roundf(p->v[i][a]);
        face.v[i][b] = roundf(p->v[i][b]);
    }
    if (!cpoly_in(&face, a, b, contact[a], contact[b])) return 0;

    if (walking) {
        for (int i = 0; i < 3; i++) n[i] = (float)(p->dn[i] >> 13) / 65536.0f;
    } else memcpy(n, p->nrm, sizeof p->nrm);
    eseg_set(g, g->p, contact);
    return 1;
}

/* a type 5 quadtree (0x1000ccf0 / 0x1000ced0): node boxes by the slab test; a leaf - its first polygon crossed; an inner
 * node - the nearest of its children's hits (each tried with the whole segment). The normal left is the last face
 * crossed (the engine's DAT_1024b408), not necessarily the nearest */
static int qt_seg(const terrain_t *t, int ni, eseg_t *g, float n[3])
{
    const qnode_t *q;
    float tn;
    int ax, k;
    if (ni < 0) return 0;
    q = &t->qn[ni];
    if (!eseg_slab(g, q->r, &tn, &ax)) return 0;
    if (q->np > 0) {
        for (k = 0; k < q->np; k++) if (eseg_poly(&t->cp[t->qidx[q->p0 + k]], g, n)) return 1;
        return 0;
    }
    {
        float best = 3.4e38f;
        eseg_t keep = *g;
        for (k = 0; k < 4; k++) {
            eseg_t gc = *g;
            if (qt_seg(t, q->ch[k], &gc, n) && gc.len < best) { best = gc.len; keep = gc; }
        }
        if (best < 2147483648.0f) { *g = keep; return 1; }
        return 0;
    }
}

/* 0x10029db0: the bounding sphere's entry along the segment - 10 when the start is inside, 3.4e38 when it misses or
 * lies past the end, 0 when the projection is shorter than the radius */
static float eseg_sphere(const float sp[4], const eseg_t *g)
{
    float v[3] = {sp[0] - g->p[0], sp[1] - g->p[1], sp[2] - g->p[2]}, c2, b, tp, e;
    if (!(sp[3] >= 1e-7f)) return 3.4e38f;
    c2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - sp[3] * sp[3];
    if (c2 < 0) return 10.0f;
    b = v[0] * g->d[0] + v[1] * g->d[1] + v[2] * g->d[2];
    if (b < 0) return 3.4e38f;
    tp = b / g->len;
    if (tp * tp - c2 < 0) return 3.4e38f;
    e = tp - sp[3];
    if (e < 0) return 0.0f;
    if (g->len <= e) return 3.4e38f;
    return e;
}

/* one entry against the segment (0x10010650 with its type's segment test); the segment ends at the hit, n the hit's
 * normal (DAT_1024b408..410) */
static int cobj_seg(const msim *s, const cobj_t *c, const float box[6], const float sph[4], float ent, eseg_t *g, float n[3])
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    if (!(g->len > 0.0f)) return 1;
    switch (c->type) {
    case 0: case 1: {   /* 0x1000d310: the box; the normal on the entry axis against the move */
        if (g->walk_length > 0) return dos_walk_slab(g, box, n);
        float tn;
        int ax;
        if (!eseg_slab(g, box, &tn, &ax)) return 0;
        eseg_len(g, tn);
        n[0] = n[1] = n[2] = 0;
        n[ax] = g->d[ax] > 0.0f ? -1.0f : 1.0f;   /* end - start after the cut (so +1 for a hit at the start itself) */
        return 1;
    }
    case 2: case 7: {   /* 0x1000d7b0: the first face crossed, in polygon order */
        int k;
        if (c->moving) {   /* where the path task has it now */
            const mech3d_part *p = &s->world->parts[c->part];
            const wtb_object *o = &p->model.objects[0];
            for (k = 0; k < o->poly_count; k++) {
                cpoly_t cp;
                float nrm[3];
                if (o->polys[k].n < 3 || !eng_poly_normal(p, &o->polys[k], nrm)) continue;
                cpoly_fill(&cp, p, &o->polys[k], nrm);
                if (eseg_poly(&cp, g, n)) return 1;
            }
            return 0;
        }
        for (k = 0; k < c->np; k++) if (eseg_poly(&t->cp[c->p0 + k], g, n)) return 1;
        return 0;
    }
    case 5:   /* GBL 0x1f1c0 tests the original quadtree bounds and the current world faces. */
        return c->root >= 0 && qt_seg(t, c->root, g, n);
    default: {   /* 3, 6, 8, 9: 0x100107b0 - the sphere: hit at its entry (the end stays when the entry is 0), the normal
                  * from its centre to the start (entry 10: the start inside) or to the end */
        const float *q;
        float l;
        if (ent > 0.0f) eseg_len(g, ent);
        q = ent == 10.0f ? g->p : g->e;
        n[0] = q[0] - sph[0]; n[1] = q[1] - sph[1]; n[2] = q[2] - sph[2];
        l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0) { n[0] /= l; n[1] /= l; n[2] /= l; }
        return 1;
    }
    }
}

/* 0x1c760 (walk 1) checks the move against scenery and skips type 6,
 * which the contact pass resolves separately. 0x1c640 (walk 2) takes the
 * nearest obstruction, including spheres, with DOS segment arithmetic.
 * walk 0 is a nearest-object query using the floating-point segment. */
static int clist_seg(const msim *s, const float p0[3], const float p1[3], int walk, float *t, float n[3], int *ci,
                     const int32_t walk_dir[3], int32_t walk_length)
{
    const terrain_t *tt = (const terrain_t *)s->terrain;
    eseg_t g0;
    int cand[4096], nc, k, hit = -1;
    float best = 3.4e38f;
    int32_t walk_hit = -1;
    if (!tt || !tt->co) return 0;
    eseg_set(&g0, p0, p1);
    if (walk_dir) {
        g0.walk_length = walk_length;
        memcpy(g0.walk_dir, walk_dir, sizeof g0.walk_dir);
    }
    if (!(g0.len > 0.0f)) return 0;
    int32_t start[3], delta[3], length = 0;
    if (walk == 2) {
        for (int axis = 0; axis < 3; axis++) {
            start[axis] = (int32_t)lrintf(p0[axis]);
            delta[axis] = (int32_t)lrintf(p1[axis]) - start[axis];
        }
        length = approx_len3_dos(delta[0], delta[1], delta[2]);
        if (length <= 0) return 0;
    }
    nc = clist_near(s, p0[0], p0[2], p1[0], p1[2], cand, 4096);
    for (k = 0; k < nc; k++) {
        const cobj_t *c = &tt->co[cand[k]];
        float box[6], sph[4], e, nn[3] = {0, 1, 0};
        eseg_t g;
        if (walk == 1 && c->type == 6) continue;
        if (!cobj_now(s, c, box, sph)) continue;
        if (tt->thing_of && c->part < tt->nparts && tt->thing_of[c->part] >= 0 && s->bld[tt->thing_of[c->part]].hp <= 0) continue;
        if (walk == 2) {
            const int32_t centre[3] = {(int32_t)lrintf(sph[0]), (int32_t)lrintf(sph[1]), (int32_t)lrintf(sph[2])};
            const int32_t entry = dos_sphere_entry(start, delta, length, centre, (int32_t)lrintf(sph[3]));
            if (entry == INT32_MAX) continue;
            e = (float)entry * g0.len / (float)length;
        } else {
            e = eseg_sphere(sph, &g0);
        }
        if (!(e < best)) continue;
        g = g0;
        if (!cobj_seg(s, c, box, sph, e, &g, nn)) continue;
        if (walk != 1 && !(g.len < best)) continue;
        best = g.len; hit = cand[k];
        walk_hit = -1;
        if (walk_dir && (c->type == 0 || c->type == 1)) {
            /* The box clip (0x1dcf0) keeps the original direction and the entry distance. */
            walk_hit = g.walk_length;
            memcpy(g_hit_dos_dir, g.walk_dir, sizeof g_hit_dos_dir);
        } else if (walk_dir && (c->type == 2 || c->type == 5 || c->type == 7)) {
            int32_t hit_delta[3];
            for (int i = 0; i < 3; i++) hit_delta[i] = (int32_t)lrintf(g.e[i]) - (int32_t)lrintf(g.p[i]);
            walk_hit = dos_segment_direction(hit_delta, 0, g_hit_dos_dir);
        }
        n[0] = nn[0]; n[1] = nn[1]; n[2] = nn[2];
    }
    if (hit < 0) return 0;
    *t = best; *ci = hit;
    if (walk_dir) g_hit_dos_length = walk_hit;
    return 1;
}

static int32_t dos_piece_sphere(const mech3d_part *part, int32_t centre[3]);

/* GBL 0x207c0 projects the new unit centre onto the first overlapping
 * type 6 sphere in list order, using the DOS length and whole centimetres. */
static int sphere_push(const msim *s, const float c[3], float R, float out[3], float n[3], int *ci)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    int k;
    if (!t || !t->co) return 0;
    for (k = 0; k < t->nco; k++) {
        const cobj_t *o = &t->co[k];
        float box[6], sph[4];
        if (o->type != 6 || !cobj_now(s, o, box, sph)) continue;
        if (t->thing_of && o->part < t->nparts && t->thing_of[o->part] >= 0 && s->bld[t->thing_of[o->part]].hp <= 0) continue;
        const mech3d_part *part = &s->world->parts[o->part];
        int32_t centre[3], delta[3];
        const int32_t radius = dos_piece_sphere(part, centre);
        if (!radius) continue;
        const int32_t rr = (int32_t)lrintf(R) + radius;
        for (int axis = 0; axis < 3; axis++) delta[axis] = (int32_t)lrintf(c[axis]) - centre[axis];
        const int32_t length = approx_len3_dos(delta[0], delta[1], delta[2]);
        if (length >= rr) continue;
        if ((part->objtype & 0xf0) == 0x50) return 0;
        for (int axis = 0; axis < 3; axis++) {
            const int32_t direction = length ? (int32_t)((int64_t)delta[axis] * 65536 / length) : (axis == 2 ? 65536 : 0);
            out[axis] = (float)(centre[axis] + (((int64_t)direction * rr + 32768) >> 16));
            n[axis] = (float)direction / 65536.0f;
        }
        *ci = k;
        return 1;
    }
    return 0;
}

/* the servo 0x1003b7e0: value += elapsed ticks x (target - value) / T, never past the target (snaps within 1e-7 of it) */
static float drive_servo(float cur, float tgt, float T, float ticks)
{
    float d = tgt - cur, inc = ticks * d / T;
    if (fabsf(d) < 1e-7f || fabsf(inc) >= fabsf(d)) return tgt;
    return cur + inc;
}
/* The engine's throttle-to-speed chain (traced session 12; was a DOS-fitted ramp). Every mech, player and AI alike:
 *  - 0x1001a180: throttle target c[0x12] = 1/64 + input +8 x c[0x2c] (stop 1/64, full 2/64; 1/64 + 1/512 turning on the
 *    spot); state != 2 (starting / shut down): c[0x12] = 1/64 and the drive c[10] = 0;
 *  - servo +0x44 (init 0x100190d0: 1/64, T = 0.2 s x 181 = 36.2 ticks, the same for every mech; stepped once a frame in
 *    0x100190d0 by 0x1003b7e0): c[0x13] follows c[0x12];
 *  - drive c[10] = (c[0x13] - 1/64) x c[0x22] (walk MP x 105.49 cm/tick at full), 0 below 1/2048 over the stop level
 *    (1/32 of full), x -0.5 in the reverse sequence (+0x84 == 2, input +0x2f), x 1.5 with MASC (top passed in);
 *  - servo +0x24 (T 36.2 ticks at init, 0x100190d0 / reset 0x10018a20): c[0xb] follows c[10]; 0x1001a180 sets its T to
 *    90.5 ticks (DOS 0x5b) while the mech's animation key carries flag 0x10 (object +0x80 bit 2, set on entering such a
 *    key, 0x1000dec0 area; Timber Wolf walk keys 6 / 9, run 16 / 19) and nothing sets it back: the first acceleration of
 *    a mission is quick, later ones slower;
 *  - 0x10019310 grounded: the velocity c[0x3d] / c[0x3f] approaches heading x c[0xb] by (target - v) / max(45, frame
 *    ticks) per tick, i.e. v += min(ticks, 45) / 45 x (target - v) per frame (DOS 0x26bxx the same, / 0x2d).
 * DOSBox (YELLSCN1, Timber Wolf from rest, FULL preset; 14-tick frames, ZMBV capture): 10 / 25 / 46 / 64 / 73 / 81 / 85 / 88
 * kph at 0.26 / 0.39 / 0.56 / 0.71 / 0.84 / 1.0 / 1.19 / 1.36 s after the throttle bar moved, top 90 - the port with this
 * rule at 30 fps: 14 / 27 / 50 / 63 / 72 / 80 / 86 / 88 (T 90.5 throughout would reach only ~64 at 1 s). The velocity is
 * kept along the heading
 * (the engine's vector lags the heading by the same 45-tick rule in a turn - not modelled). */
/* The DOS edition's throttle servo (MW2.EXE 0x49b80, set up by 0x49b40 from 0x266e0): the same rule in integers - c[0x13]
 * in 16.16 with the stop level 0x400 and full 0x400 over it (the units here: 1/1024 of full), tau = chop(0.2 x 182) = 36
 * (0x49b49 x 182.0 at 0x9342c, 0x5c3c2 chop), step = (frame ticks x (target - value)) / 36 by imul / idiv (toward zero),
 * snapped to the target when it reaches it. The truncation stalls the servo once frame ticks x |diff| < 36: it stops short
 * of the target by a frame-rate dependent amount (frames of 14+ ticks 2 units or less, 6-7 ticks (30 fps) 5, 3 ticks 11).
 * The port normalises it to the 30 fps reference: no step while 6 x |diff| < 36 (|diff| 5 or less), and at least one
 * unit otherwise (higher frame rates). DOSBox YELLSCN1 (Timber Wolf, start heading 158, from STOP): presets 3 / 7 / 9 read
 * 30 / 70 / 90 kph at 1024x768 (~5 fps), 28 / 69 / 90 in MCGA at cycles 40000 (~30 fps) - 339 - 5 = 334 and 791 - 5 =
 * 786 units through the readout's estimate (0x32085) give 28 / 69 */
static float dos_thr_servo(float cur, float tgt, float ticks)
{
    long v = lrintf(cur * 1024.0f), t = lrintf(tgt * 1024.0f), d = t - v, st;
    if (6 * labs(d) < 36) return cur;   /* stalled (at 30 fps: |diff| <= 5) */
    st = (long)(ticks * (float)d) / 36;
    if (st == 0) st = d > 0 ? 1 : -1;
    if (labs(st) >= labs(d)) return (float)t / 1024.0f;
    return (float)(v + st) / 1024.0f;
}
/* the leg turn demand c[0xe] walking (GBL 0x28054..0x280ed): input = +0xc on the 1024 scale, spd = c[0xb] in cm/s; kv =
 * c[0xb] (16.16 cm/tick) / 10000 (idiv, toward zero; ~km/h): 0 when kv is 0 for a computer-run unit, or for the player
 * with the throttle gain c[0x2d] at 0 (immobile); else (input / 1024, toward zero in 16.16) x 90 x cos(min(80, kv) deg)
 * (the 2.29 table, 0x3b338). Airborne (object +0x80 bit 4): the autopilot on (c[0x30]) keeps the last demand, else 0 */
float msim_leg_demand(float input, float spd, int player, float gain, int airborne, int autopilot, float prev)
{
    if (airborne) return autopilot ? prev : 0.0f;
    const int32_t input_fixed = (int32_t)(input * 65536.0f);
    const int32_t speed_fixed = (int32_t)lrintf(spd * (65536.0f / 182.0f));
    return (float)ground_leg_demand(input_fixed, speed_fixed, player && gain > 0.0f) / 65536.0f;
}
/* a whole-turn twist (a turret, GBL 0x2f1a9..0x2f1d3 then the servo 0x4a9d0): the value taken round to within 180 degrees
 * of the demand, then stepped toward it; returned within +-180 */
float msim_twist_round(float cur, float demand, float T, float ticks)
{
    cur = demand - wrap180(demand - cur);
    return wrap180(drive_servo(cur, demand, T, ticks));
}
float msim_dos_len(float x, float y, float z) { return oct_len(x, y, z); }
float msim_servo(float cur, float tgt, float T, float ticks) { return drive_servo(cur, tgt, T, ticks); }
void msim_drive_step(float *thr, float *spd, float *vel, float thr_target, float rev, float top, int drive, int slow, float ticks)
{
    float c10;
    if (!drive) thr_target = 0;
    /* DOS: tau 36 / 0x5b = 91 ticks (0x266e0 chop(0.2 x 182), 0x27f.. 0x5b); the 3Dfx DLL 36.2 / 90.5 (x 181) */
    *thr = dos_thr_servo(*thr, thr_target, ticks);
    c10 = (!drive || fabsf(*thr) < 1.0f / 32.0f) ? 0.0f : *thr * top * (*thr < 0 ? 0.5f : 1.0f) * rev;
    *spd = drive_servo(*spd, c10, slow ? 91.0f : 36.0f, ticks);
    *vel += (*spd - *vel) * (ticks < 45.0f ? ticks / 45.0f : 1.0f);
}
/* DOS MW2.EXE keeps c[0x22] as an integer (cm/tick per 1/65536 of throttle over the stop level 0x400): walk MP x
 * 0x697e98 (105.49 in 16.16) rounded (0x4cd46), then (c22 << 16) / the gravity ratio 0x957b4, truncated (0x26973); the
 * ratio is (0x957b0 << 16) / 0x794 (0x14f67), 0x957b0 = PLNT g (16.16) x 0x794 (0.0296) rounded (PLNT handler). Full
 * throttle (0x400 over the stop level) = c22 / 64 cm/tick. Timber Wolf (5 MP) on YELL (0.9 g): 527 -> 585 = 9.1406
 * cm/tick (the 3Dfx DLL's floats: 9.1575). No clamp either way (low gravity speeds mechs up): DOSBox ORANSCN1 (0.6 g)
 * FULL at heading 180 - Timber Wolf (5 MP) 133 kph, Nova NVA00STD (6 MP) 160; Nova THROTTLE_8 124, THROTTLE_7 106 */
float msim_top_speed(int walk_mp, float gravity_g)
{
    int64_t grav = combat_gravity_fixed(gravity_g);
    int64_t ratio = grav > 0 ? (grav << 16) / 0x794 : 65536, c22 = ((int64_t)walk_mp * 0x697e98 + 0x8000) >> 16;
    if (ratio <= 0) ratio = 65536;
    c22 = (c22 << 16) / ratio;
    return (float)c22 / 64.0f * 182.0f;
}
/* DOS 0x4684c: THROTTLE_STOP .. _FULL (actions 0x1a + n) set the input +8 to n x 113 (16.16), so FULL is 1017 / 1024 of
 * the 0x400 full scale - 0.68 % short; the 3Dfx DLL (0x10038133) uses n / 576 exactly. DOSBox YELLSCN1 confirms the DOS
 * value: the Timber Wolf's FULL top reads 90 / 84 / 82 / 91 kph at headings 158 / 142 / 128 / 193 degrees, which only
 * 1017 x 585 / 65536 = 9.078 cm/tick (59.5 km/h) gives through the readout's estimate (60 km/h gives 91 / 84 / 84 / 91) */
float msim_throttle_preset(int n) { return (float)(n * 113) / 1024.0f; }
/* The directional jets' drag (DOS 0x26ba2..0x26cxx; 3Dfx 0x100194fa..0x10019618 the same in floats): L = c[0x22] x 0x1400 /
 * 2 (2.5 x the top walking speed, 16.16), L2 = L^2 >> 16 rounded, k = ((T - ((T << 16) / L) / 3) << 16) / (L2 - (3 L >> 2)),
 * B = ((T - (k L2 >> 16 rounded)) << 16) / L, all truncating; drag = (k S >> 16 + B) S >> 16 - so the terminal speed is
 * ~L as in the floats, but k is a few units (Nova on ORAN: k = 3 for the floats' 3.85, B = +33 for -1.6), which slows
 * the middle of the climb: DOSBox ORANSCN1 Nova, backward jets from rest, 144 / 207 / 267 kph at 0.92 / 1.42 / 1.92 s -
 * the integers give 149 / 215 / 267, the floats 154 / 223 / 277 */
static void dos_jet_drag(int32_t thrust, int32_t walk, int64_t *quadratic, int64_t *linear)
{
    const int64_t limit = (int64_t)walk * 0xa00;
    *quadratic = *linear = 0;
    if (thrust < 1 || limit < 1) return;
    const int64_t square = (limit * limit + 32768) >> 16;
    const int64_t divisor = square - limit * 3 / 4;
    if (divisor == 0) return;
    *quadratic = (thrust - ((int64_t)thrust * 65536 / limit) / 3) * 65536 / divisor;
    *linear = (thrust - ((*quadratic * square + 32768) >> 16)) * 65536 / limit;
}

void msim_jet_drag(float thrust, float top_cm_s, float *k, float *B)
{
    int64_t quadratic, linear;
    dos_jet_drag((int32_t)lrintf(thrust * 65536.0f), (int32_t)lrintf(top_cm_s * 64.0f / 182.0f), &quadratic, &linear);
    *k = (float)quadratic / 65536.0f;
    *B = (float)linear / 65536.0f;
}

/* GBL 0x26f12 calculates drag from both velocity components. The
 * directional jet branches consume it together with their thrust. */
void msim_dos_air_motion(int32_t heading, int32_t thrust, int32_t walk, int direction, int32_t ticks,
                         int32_t velocity[2], int32_t move[2])
{
    int32_t acceleration[2] = {0};
    if (direction) {
        int64_t quadratic, linear;
        const int32_t speed = approx_len3_dos(velocity[0], 0, velocity[1]);
        dos_jet_drag(thrust, walk, &quadratic, &linear);
        if (speed > 0 && (quadratic != 0 || linear != 0)) {
            const int64_t drag = ((((quadratic * speed + 32768) >> 16) + linear) * speed + 32768) >> 16;
            for (int axis = 0; axis < 2; axis++) acceleration[axis] = (int32_t)(-drag * velocity[axis] / speed);
        }
        const int32_t sin_yaw = dos_sin(heading) >> 13, cos_yaw = dos_cos(heading) >> 13;
        const int32_t thrust_x = (int32_t)(((int64_t)thrust * sin_yaw + 32768) >> 16);
        const int32_t thrust_z = (int32_t)(((int64_t)thrust * cos_yaw + 32768) >> 16);
        if (direction <= 2) {
            acceleration[0] += direction == 1 ? -thrust_z : thrust_z;
            acceleration[1] += direction == 1 ? thrust_x : -thrust_x;
        } else {
            acceleration[0] += direction == 3 ? thrust_x : -thrust_x;
            acceleration[1] += direction == 3 ? thrust_z : -thrust_z;
        }
    }
    dos_horizontal_step(ticks, acceleration, velocity, move, 0);
}
float msim_ground(const msim *s, float x, float z, float y) { return msim_ground_n(s, x, z, y, NULL); }
float msim_draw_y(const msim *s, int i)
{
    if (i < 0 || i >= s->actor_count) return 0.0f;
    return s->units[i].y + (s->draw_lift ? s->draw_lift[i] : 0.0f);
}

int msim_wall_at(const msim *s, float x, float z, float n[3])
{
    const terrain_t *t = s ? (const terrain_t *)s->terrain : NULL;
    int k;
    if (!t) return 0;
    for (k = 0; k < t->nwall; k++) {
        const box_t *b = &t->wall[k];
        if (x < b->minx || x > b->maxx || z < b->minz || z > b->maxz) continue;
        if (n) {   /* the face nearest the point: its outward normal */
            float dl = x - b->minx, dr = b->maxx - x, dn = z - b->minz, df = b->maxz - z, m = fminf(fminf(dl, dr), fminf(dn, df));
            n[0] = m == dl ? -1.0f : m == dr ? 1.0f : 0.0f; n[1] = 0; n[2] = m == dn ? -1.0f : m == df ? 1.0f : 0.0f;
        }
        return 1;
    }
    return 0;
}

/* the projectile segment o..o+dv against the world objects (see combat_step): the nearest hit's fraction and part */
/* one collision-list object against the step o..o+dv (0x100103e0): its bounding sphere sp, world box bx; *tt the hit */
static int shot_one(msim *s, int pi, const float *sp, const float *bx, const float o[3], const float dv[3], float len, float *tt)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    const mech3d_part *bp = &s->world->parts[pi];
    float cxs, cys, czs, c2, pr, ent, t0 = 0.0f, t1 = 1.0f;
    int j, out = 0;
    if (bp->hidden) return 0;
    if (t && t->thing_of && pi < t->nparts && t->thing_of[pi] >= 0 && s->bld[t->thing_of[pi]].hp <= 0) return 0;
    /* 0x10029db0: inside -> 10 cm, else (projection - radius), past the step's end -> no hit */
    cxs = sp[0] - o[0]; cys = sp[1] - o[1]; czs = sp[2] - o[2];
    c2 = cxs * cxs + cys * cys + czs * czs - sp[3] * sp[3];
    if (sp[3] < 1e-7f) return 0;
    if (c2 < 0) ent = 10.0f;
    else {
        pr = (cxs * dv[0] + cys * dv[1] + czs * dv[2]) / len;
        if (pr < 0 || pr * pr - c2 < 0) return 0;
        ent = pr - sp[3];
        if (ent < 0) ent = 0;
        if (ent >= len) return 0;
    }
    if (bp->coll == 3 || bp->coll == 6 || bp->coll == 8 || bp->coll == 9) { *tt = ent / len < 1.0f ? ent / len : 1.0f; return 1; }
    for (j = 0; j < 3 && !out; j++) {   /* the world box */
        if (fabsf(dv[j]) < 1e-6f) { if (o[j] < bx[j] || o[j] > bx[3 + j]) out = 1; continue; }
        {
            float ta = (bx[j] - o[j]) / dv[j], tc = (bx[3 + j] - o[j]) / dv[j];
            if (ta > tc) { float tq = ta; ta = tc; tc = tq; }
            if (ta > t0) t0 = ta;
            if (tc < t1) t1 = tc;
            if (t0 > t1) out = 1;
        }
    }
    if (out) return 0;
    *tt = t0;
    return 1;
}

static int shot_objects(msim *s, const float o[3], const float dv[3], float *tb, int *part, int projectile_step, float contact[3])
{
    terrain_t *t = (terrain_t *)s->terrain;
    float len = sqrtf(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]), lo[2], hi[2];
    int cx0, cx1, cz0, cz1, cx, cz, found = 0;
    if (!s->world || len <= 0) return 0;
    if (t && t->co) {
        /* GBL 0x1f310 tests model faces from the front, in authored order.
         * Type 5 uses the terrain quadtree. */
        const float end[3] = {o[0] + dv[0], o[1] + dv[1], o[2] + dv[2]};
        int candidates[4096];
        const int count = clist_near(s, o[0], o[2], end[0], end[2], candidates, 4096);
        for (int k = 0; k < count; k++) {
            const cobj_t *c = &t->co[candidates[k]];
            if ((c->type != 2 && c->type != 5 && c->type != 7) || s->world->parts[c->part].hidden) continue;
            const int thing = shot_thing(s, c->part);
            if (thing >= 0 && s->bld[thing].hp <= 0) continue;
            float normal[3], box[6], sphere[4];
            if (!cobj_now(s, c, box, sphere)) continue;
            eseg_t g;
            eseg_set(&g, o, end);
            g.projectile_step = projectile_step;
            const int hit = cobj_seg(s, c, box, sphere, 0.0f, &g, normal);
            if (hit && g.len / len < *tb) {
                *tb = g.len / len;
                *part = c->part;
                if (contact) memcpy(contact, g.e, sizeof g.e);
                found = 1;
            }
        }
    }
    if (s->paths) {   /* carried parts (path tasks): their sphere and box as they are now */
        int q;
        for (q = 0; q < s->world->part_count; q++) {
            const mech3d_part *p = &s->world->parts[q];
            float bx[6], sp[4], r2 = 0, tt;
            int k, j;
            if (!p->moving || p->hidden || p->coll < 0 || p->coll > 9 ||
                p->coll == 2 || p->coll == 4 || p->coll == 5 || p->coll == 7) continue;
            if (part_box(p, bx, bx + 3) != 0) continue;
            for (j = 0; j < 3; j++) sp[j] = (bx[j] + bx[3 + j]) * 0.5f;
            if ((sp[0] - o[0]) * (sp[0] - o[0]) + (sp[2] - o[2]) * (sp[2] - o[2]) > (len + 30000.0f) * (len + 30000.0f)) continue;
            for (k = 0; k < p->model.objects[0].vert_count; k++) {
                float w[3], d2;
                part_vertex(p, &p->model.objects[0].verts[k], w);
                d2 = (w[0] - sp[0]) * (w[0] - sp[0]) + (w[1] - sp[1]) * (w[1] - sp[1]) + (w[2] - sp[2]) * (w[2] - sp[2]);
                if (d2 > r2) r2 = d2;
            }
            sp[3] = sqrtf(r2);
            if (shot_one(s, q, sp, bx, o, dv, len, &tt) && tt < *tb) {
                *tb = tt; *part = q; found = 1;
                if (contact) for (int axis = 0; axis < 3; axis++) contact[axis] = o[axis] + dv[axis] * tt;
            }
        }
    }
    if (!t || !t->ocell) return found;
    terrain_next_stamp(t);
    lo[0] = fminf(o[0], o[0] + dv[0]); hi[0] = fmaxf(o[0], o[0] + dv[0]);
    lo[1] = fminf(o[2], o[2] + dv[2]); hi[1] = fmaxf(o[2], o[2] + dv[2]);
    cx0 = (int)floorf((lo[0] - t->x0) / t->cs); cx1 = (int)floorf((hi[0] - t->x0) / t->cs);
    cz0 = (int)floorf((lo[1] - t->z0) / t->cs); cz1 = (int)floorf((hi[1] - t->z0) / t->cs);
    if (cx1 < 0 || cz1 < 0 || cx0 >= t->gw || cz0 >= t->gh) return found;
    if (cx0 < 0) cx0 = 0;
    if (cz0 < 0) cz0 = 0;
    if (cx1 >= t->gw) cx1 = t->gw - 1;
    if (cz1 >= t->gh) cz1 = t->gh - 1;
    for (cz = cz0; cz <= cz1; cz++)
        for (cx = cx0; cx <= cx1; cx++) {
            const cell_t *c = &t->ocell[cz * t->gw + cx];
            int k;
            for (k = 0; k < c->n; k++) {
                int oi = c->idx[k], pi = t->obj[oi];
                float tt;
                if (t->stamp[pi] == t->stamp_now) continue;
                t->stamp[pi] = t->stamp_now;
                if (shot_one(s, pi, t->obj_sph[oi], t->obj_box[oi], o, dv, len, &tt) && tt < *tb) {
                    *tb = tt; *part = pi; found = 1;
                    if (contact) for (int axis = 0; axis < 3; axis++) contact[axis] = o[axis] + dv[axis] * tt;
                }
            }
        }
    return found;
}
static int shot_thing(const msim *s, int part)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    return t && t->thing_of && part >= 0 && part < t->nparts ? t->thing_of[part] : -1;
}

/* the moving parts' world boxes now (terrain_t mov), and their avoidance footprints (msim_set_world adds them last) */
static void mov_refresh(msim *s)
{
    terrain_t *t = (terrain_t *)s->terrain;
    int k;
    if (!s->world) return;
    for (k = 0; t && k < t->nmov; k++) {
        float *b = t->mov_box[k];
        int pi = t->mov[k];
        if (pi >= s->world->part_count || s->world->parts[pi].hidden || part_box(&s->world->parts[pi], b, b + 3) != 0) {
            b[0] = b[1] = b[2] = b[3] = b[4] = b[5] = -1e30f;   /* gone: a point far away, never hit */
        }
    }
    for (k = 0; t && k < t->nco; k++) {
        const cobj_t *c = &t->co[k];
        if (c->type == 5 && c->moving && !s->world->parts[c->part].hidden)
            qt_faces_update(t, c, &s->world->parts[c->part]);
    }
    for (k = 0; s->obstacles && s->obstacle_part && k < s->obstacle_count; k++) {
        float mn[3], mx[3];
        int pi = s->obstacle_part[k];
        if (pi < 0 || pi >= s->world->part_count || !s->world->parts[pi].moving) continue;
        if (s->world->parts[pi].hidden || part_box(&s->world->parts[pi], mn, mx) != 0) mn[0] = mn[2] = mx[0] = mx[2] = -1e30f;
        s->obstacles[k][0] = mn[0]; s->obstacles[k][1] = mx[0]; s->obstacles[k][2] = mn[2]; s->obstacles[k][3] = mx[2];
    }
}

int msim_can_step(const msim *s, float x0, float z0, float x, float z, float y)
{
    return msim_can_step_hr(s, x0, z0, x, z, y, 550.0f, 545.0f);
}
/* the normal of the surface that refused the last msim_can_step_hr step (the engine's hit normal DAT_1024b420..428,
 * which 0x1000c1f0 takes for the collision damage: normal y over cos 45 -> the legs, else a side by direction) */
static int refuse(const float n[3]) { g_block_n[0] = n[0]; g_block_n[1] = n[1]; g_block_n[2] = n[2]; return 0; }
/* H = the mech's centre height above its feet (MGEO int[0]), R = its contact radius (int[6]) */
/* unit k's contact sphere (centre q, radius *r2) and velocity ov (cm/tick); 0 when it has none (destroyed) */
static int unit_sphere(const msim *s, int k, float q[3], float *r2, float ov[3])
{
    if (k < 0) {
        if (s->player_unit.destroyed) return 0;
        q[0] = s->player[0]; q[1] = s->player_unit.y + s->player_centre_h; q[2] = s->player[2]; *r2 = s->player_radius;
        ov[0] = s->player_vel[0]; ov[1] = s->player_vel[1]; ov[2] = s->player_vel[2];
    } else {
        int air;
        float sp, side, hh;
        if (s->units[k].destroyed) return 0;
        q[0] = (float)s->actors[k].mech.origin[0]; q[1] = msim_unit_centre_y(s, k);
        q[2] = (float)s->actors[k].mech.origin[2]; *r2 = s->radius ? s->radius[k] : 450.0f;
        air = s->units[k].y > s->units[k].ground + 1.0f;
        sp = (air && s->air_speed ? s->air_speed[k] : s->minds ? s->minds[k].speed : 0.0f) / 182.0f;
        side = s->across ? s->across[k] / 182.0f : 0.0f;
        hh = s->actors[k].mech.heading * 3.14159265f / 180.0f;
        ov[0] = sinf(hh) * sp + cosf(hh) * side;
        ov[1] = air || (s->fly_y && !isnan(s->fly_y[k])) ? s->units[k].vy : 0.0f;
        ov[2] = cosf(hh) * sp - sinf(hh) * side;
    }
    return 1;
}
/* the normal from q to p (unit), the engine's (0, 0, 1) for coincident centres (0x1000ba20). (DOS, MW2.EXE 0x200d0, takes
 * every length here - the contact distance, this normal's divisor, the bounce and damage speeds, the wall-impact speed
 * 0x1fca0 and the sphere push 0x20570 - as the approximation max + (mid + min) / 4; modelled alone, without DOS's whole-cm
 * positions, it made TNJ1's slide 10.5 s against DOSBox's 8 s (the true length: 8 s), so every edition keeps the 3D
 * editions' true length, 0x10030330) */
static void contact_normal(const float p[3], const float q[3], float d, float n[3])
{
    if (d > 1e-3f) { n[0] = (p[0] - q[0]) / d; n[1] = (p[1] - q[1]) / d; n[2] = (p[2] - q[2]) / d; }
    else { n[0] = 0; n[1] = 0; n[2] = 1.0f; }
}
int msim_unit_contact(const msim *s, int self, const float p0[3], const float p1[3], float n[3], float c[3], float *rr, float ov[3])
{
    float r1 = self >= 0 ? (s->radius ? s->radius[self] : 450.0f) : s->player_radius;
    int k;
    for (k = -1; k < s->actor_count; k++) {
        float q[3], r2, d1, d0, rs, v[3];
        if (k == self || !unit_sphere(s, k, q, &r2, v)) continue;
        rs = r1 + r2;
        if (r1 >= DOS_LARGE_CONTACT_RADIUS || r2 >= DOS_LARGE_CONTACT_RADIUS) {
            /* GBL 0x20320 compares the destination with the contact sphere, including when
             * the mover was already inside it. Use whole centimetres and 16.16 for its normal. */
            const int32_t dx = (int32_t)floorf(p1[0] + 0.5f) - (int32_t)floorf(q[0] + 0.5f);
            const int32_t dy = (int32_t)floorf(p1[1] + 0.5f) - (int32_t)floorf(q[1] + 0.5f);
            const int32_t dz = (int32_t)floorf(p1[2] + 0.5f) - (int32_t)floorf(q[2] + 0.5f);
            const int32_t len = approx_len3_dos(dx, dy, dz);
            const int other_flight = k >= 0 && s->minds && s->fly_y && !isnan(s->fly_y[k]);
            /* 0x20391 acknowledges contact already reported by an earlier unit,
             * including when this attempt ends exactly on the surface. */
            const int reciprocal = other_flight && k < self && !isnan(s->fly_y[self]) &&
                                   s->minds[k].flight_contact == self;
            if (!reciprocal && len >= rs) continue;
            if (other_flight) memcpy(v, s->minds[k].flight_attempt, sizeof v);
            if (len) {
                n[0] = (float)((int64_t)dx * 65536 / len) / 65536.0f;
                n[1] = (float)((int64_t)dy * 65536 / len) / 65536.0f;
                n[2] = (float)((int64_t)dz * 65536 / len) / 65536.0f;
            } else contact_normal(p1, q, 0, n);
        } else {
            d1 = sqrtf((p1[0] - q[0]) * (p1[0] - q[0]) + (p1[1] - q[1]) * (p1[1] - q[1]) + (p1[2] - q[2]) * (p1[2] - q[2]));
            d0 = sqrtf((p0[0] - q[0]) * (p0[0] - q[0]) + (p0[1] - q[1]) * (p0[1] - q[1]) + (p0[2] - q[2]) * (p0[2] - q[2]));
            if (d1 >= rs || d1 >= d0) continue;
            contact_normal(p1, q, d1, n);
        }
        /* GBL 0x20790 returns on the first contact in unit order. */
        *rr = rs;
        c[0] = q[0]; c[1] = q[1]; c[2] = q[2];
        ov[0] = v[0]; ov[1] = v[1]; ov[2] = v[2];
        return k;
    }
    return -2;
}
int msim_unit_inside(const msim *s, int self, int other, const float p1[3], float n[3], float c[3], float *rr, float ov[3])
{
    float r1 = self >= 0 ? (s->radius ? s->radius[self] : 450.0f) : s->player_radius, q[3], r2, d;
    if (other == self || other < -1 || other >= s->actor_count || !unit_sphere(s, other, q, &r2, ov)) return 0;
    d = sqrtf((p1[0] - q[0]) * (p1[0] - q[0]) + (p1[1] - q[1]) * (p1[1] - q[1]) + (p1[2] - q[2]) * (p1[2] - q[2]));
    if (d >= r1 + r2) return 0;   /* 0x1000ba20: dist >= r1 + r2 -> no contact */
    *rr = r1 + r2; c[0] = q[0]; c[1] = q[1]; c[2] = q[2];
    contact_normal(p1, q, d, n);
    return 1;
}

int msim_contact_retest(const float p1[3], const float q[3], float rr, float projected[3])
{
    /* on whole cm: n = d << 16 / est (idiv, toward 0); the end = q + (n x R) >> 16 rounded at bit 15; the second try
     * (GBL 0x27479, base DOS 0x27109) tests the same end: est(end - q) < R refuses it */
    int32_t d[3], e[3], R = (int32_t)lrintf(rr), L;
    int k;
    for (k = 0; k < 3; k++) d[k] = (int32_t)floorf(p1[k] + 0.5f) - (int32_t)floorf(q[k] + 0.5f);
    L = approx_len3_dos(d[0], d[1], d[2]);
    for (k = 0; k < 3; k++) {
        int64_t n16 = L == 0 ? (k == 2 ? 0x10000 : 0) : ((int64_t)d[k] * 65536) / L, pr = n16 * R;
        e[k] = (int32_t)(pr >> 16) + (int32_t)((pr >> 15) & 1);
        if (projected) projected[k] = floorf(q[k] + 0.5f) + (float)e[k];
    }
    return approx_len3_dos(e[0], e[1], e[2]) < R;
}

int msim_unit_contact_retry(const msim *s, int self, const float start[3], const float end[3],
                            const float centre[3], float sum, float height, float projected[3])
{
    float normal[3], other[3], radius, velocity[3];
    if (msim_contact_retest(end, centre, sum, projected) ||
        msim_unit_contact(s, self, start, projected, normal, other, &radius, velocity) != -2)
        return 1;
    /* GBL 0x27479 repeats the entire movement test. A unit contact
     * reports a null scenery object. If the retry reports a scenery
     * object instead, 0x2748a restores the original position. */
    if (msim_can_move(s, start[0], start[2], projected[0], projected[2],
                      start[1] - height, projected[1] - start[1], height,
                      self < 0 ? s->player_radius : s->radius[self]))
        return 0;
    memcpy(projected, start, 3 * sizeof *projected);
    return 1;
}

float msim_contact_bounce_speed(const float v[3], const float other[3])
{
    /* GBL 0x206e9 copies the other unit's Z velocity before computing the
     * octagonal relative speed. The minimum bounce is 1 cm per tick. */
    const int32_t dx = (int32_t)lrintf((v[0] - other[0]) * 65536.0f);
    const int32_t dy = (int32_t)lrintf((v[1] - other[1]) * 65536.0f);
    const int32_t z = (int32_t)lrintf(other[2] * 65536.0f);
    const int32_t speed = approx_len3_dos(dx, dy, z);
    return (float)(speed > 0x20000 ? speed >> 1 : 0x10000) / 65536.0f;
}

void msim_block_normal(float n[3]) { n[0] = g_block_n[0]; n[1] = g_block_n[1]; n[2] = g_block_n[2]; }
const char *msim_block_what(void) { return g_block_what; }
int msim_world_impact(const msim *s, float x0, float z0, float *x, float *z, float y, float H, float R, const float n_in[3],
                      float heading_deg, float *speed, float *across)
{
    float dy = 0.0f, vy = 0.0f;
    (void)n_in;
    return msim_world_impact3(s, x0, z0, x, z, y, &dy, H, R, heading_deg, speed, across, &vy);
}

int msim_world_impact3(const msim *s, float x0, float z0, float *x, float *z, float y, float *dy, float H, float R,
                       float heading_deg, float *speed, float *across, float *vy)
{
    /* engine 0x1000b5e0, the world hit (0x10010530): the move's segment (centre to centre, extended R ahead) ends at the
     * hit; the touching point is that hit less R along the move - behind the start when the hit is nearer than R
     * (0x1000b060(hit - extension)); d = the move's unit direction, r = d - 2 (d . n) n its reflection by the hit normal
     * (DAT_1024b420..428, 0x10247140 2.0); the position = the touching point + r x the untravelled distance x 0.25
     * (0x10247148) when any is left, the velocity +0xf4..0xfc = r x |attempted velocity +0x100..0x108| x -0.25
     * (0x10247144) - a vector (its part across the heading returned in *across). A DOS type 6 sphere (0x20a6a)
     * sets the unit on its surface and writes a velocity of -4 units of 16.16 multiplied by its contact normal.
     * 0x10019310 then tries the move from where the unit stood to that position again (second 0x1000b5e0 call,
     * 0x10019a61; its own result discarded): refused, the velocity is doubled (0x102473d4) and the unit keeps the new
     * position when the object hit is the same as the first time (0x10019a6a; a terrain piece is an object), else it
     * stays where it stood (0x10019a76). Returns bit 0: it stayed; bit 1: harmless - the normal left (the second try's
     * when refused) has y above cos 45 (0x3f350481) and the feet are within 10 m above / 100 m below the ground there
     * (0x10019c30): no damage, no sound, the contact count cleared (0x10019c4e) */
    /* In 3D (the move's dy: airborne, 0x10019310 passes the vertical part with the horizontal): the segment, the touching
     * point (hit - the extension, msim_can_move), the reflection and the untravelled part are the 3D ones, the attempted
     * velocity |(vh, vy)|; *dy returns the vertical move made, *vy the new vertical velocity (cm/tick: the reflected one's
     * y; the engine's +0xf8). */
    float dx = *x - x0, dz = *z - z0, len = sqrtf(dx * dx + *dy * *dy + dz * dz), n[3], bx, by, bz, v, hh, vel[3], g, ext;
    int kind, id1, ret = 0, k;
    if (msim_can_move(s, x0, z0, *x, *z, y, *dy, H, R)) return 0;
    kind = g_hit_kind; id1 = g_block_id; ext = g_hit_ext;
    memcpy(n, g_block_n, sizeof n);
    g_impact_part = id1;
    memcpy(g_impact_at, g_hit_at, sizeof g_impact_at);
    hh = heading_deg * 3.14159265f / 180.0f;
    v = (across ? sqrtf(*speed * *speed + *across * *across) : fabsf(*speed)) / 182.0f;   /* |the attempted velocity|, cm/tick */
    v = sqrtf(v * v + *vy * *vy);
    if (kind == 2) {
        bx = g_push[0]; by = g_push[1] - H; bz = g_push[2];
        for (k = 0; k < 3; k++) vel[k] = floorf(n[k] * -4.0f + 0.5f) / 65536.0f;
    } else if (g_hit_dos_length >= 0) {
        /* GBL 0x2013c reflects the direction from the start to the clipped hit. */
        const int32_t original = approx_len3_dos((int32_t)lrintf(dx), (int32_t)lrintf(*dy), (int32_t)lrintf(dz));
        const int32_t contact = g_hit_dos_length - (int32_t)ext;
        const int32_t remaining = original > contact ? original - contact : 0;
        const int32_t normal[3] = {(int32_t)(n[0] * 65536.0f), (int32_t)(n[1] * 65536.0f), (int32_t)(n[2] * 65536.0f)};
        const float velocity_scale = 65536.0f / 182.0f;
        const float cross = across ? *across : 0.0f;
        const int32_t speed16 = approx_len3_dos((int32_t)lrintf((*speed * sinf(hh) + cross * cosf(hh)) * velocity_scale),
                                               (int32_t)lrintf(*vy * 65536.0f),
                                               (int32_t)lrintf((*speed * cosf(hh) - cross * sinf(hh)) * velocity_scale));
        int32_t dot = 0;
        for (k = 0; k < 3; k++) dot += (int32_t)projectile_mul_round(2 * normal[k], g_hit_dos_dir[k]);
        float pos[3] = {x0, y, z0};
        for (k = 0; k < 3; k++) {
            const int32_t reflected = g_hit_dos_dir[k] - (int32_t)projectile_mul_round(normal[k], dot);
            pos[k] += (float)projectile_mul_round(g_hit_dos_dir[k], contact);
            pos[k] += (float)(projectile_mul_round(reflected, remaining) >> 2);
            vel[k] = (float)projectile_mul_round(reflected, (-speed16) >> 2) / 65536.0f;
        }
        bx = pos[0]; by = pos[1]; bz = pos[2];
    } else {
        float ux = dx / len, uy = *dy / len, uz = dz / len, dn = ux * n[0] + uy * n[1] + uz * n[2], r[3], tch = g_hit_t - ext, u = len - tch;
        r[0] = ux - 2.0f * dn * n[0]; r[1] = uy - 2.0f * dn * n[1]; r[2] = uz - 2.0f * dn * n[2];
        bx = x0 + ux * tch; by = y + uy * tch; bz = z0 + uz * tch;
        if (u > 0.0f) {
            bx += r[0] * u * 0.25f; bz += r[2] * u * 0.25f;
            if (*dy != 0.0f) by += r[1] * u * 0.25f;   /* walking stays level (the port's walking move has no y part) */
        }
        for (k = 0; k < 3; k++) vel[k] = r[k] * v * -0.25f;
    }
    if (!msim_can_move(s, x0, z0, bx, bz, y, by - y, H, R)) {   /* the second try (0x10019a61: new - old, in 3D) */
        for (k = 0; k < 3; k++) vel[k] *= 2.0f;
        if (g_block_id != id1) { bx = x0; by = y; bz = z0; ret |= 1; }
    } else memcpy(g_block_n, n, sizeof n);
    *x = bx; *z = bz; *dy = by - y; *vy = vel[1];
    *speed = (vel[0] * sinf(hh) + vel[2] * cosf(hh)) * 182.0f;
    if (across) *across = (vel[0] * cosf(hh) - vel[2] * sinf(hh)) * 182.0f;
    g = by - msim_ground(s, bx, bz, by + H);   /* the feet over the ground there (0x10010080 at the centre) */
    if (g_block_n[1] > 0.70710677f && g < 1000.0f && g > -10000.0f) ret |= 2;
    return ret;
}

/* collision damage to the object walked into (engine 0x1000c3c0, the impact of a unit that touched no unit): its thing
 * takes (|v| - 3.0694) x 0.050123 x 3 (0x1024715c..164) at the object's centre (0x10046c20) whatever the Collision
 * Damage setting (the unit's own share is that setting's, 0x1000c1f0); the class 0xb0 branch before it (0x1000c3cb:
 * 50 to each leg, an explosion at the object, destroyed) runs only with DAT_1024ffcc set - the network game (SimMain's
 * session argument, 0x10008a8d; switch /N) */
void msim_impact_damage(msim *s, int owner, float speed)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    int pi = g_impact_part;
    if (!(speed > 200000.0f / 65536.0f) || !t || !t->thing_of || pi < 0 || pi >= t->nparts || t->thing_of[pi] < 0) return;
    building_damage(s, t->thing_of[pi], (float)(int)((speed - 200000.0f / 65536.0f) * (3.0f * 65536.0f / 1300000.0f)), owner, g_impact_at);   /* GBL 0x20d0c: 0x52cd0(thing, damage >> 16) */
}
/* the object of the last impact is destructible (its thing; the impact sound 0xc8 MECBLDC1, else 0xe5 MECMTNHD:
 * 0x10019cf8 tests the object's +3 bit 1) */
int msim_impact_destructible(const msim *s)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    int pi = g_impact_part;
    return t && t->thing_of && pi >= 0 && pi < t->nparts && t->thing_of[pi] >= 0;
}

int msim_can_step_hr(const msim *s, float x0, float z0, float x, float z, float y, float H, float R)
{
    return msim_can_move(s, x0, z0, x, z, y, 0.0f, H, R);
}

/* GBL 0x20042 adjusts the collision test along a 16.16 direction. */
static int32_t dos_move_extension(const int32_t delta[3], int32_t height, int32_t radius, int32_t end[3])
{
    const int32_t len = approx_len3_dos(delta[0], delta[1], delta[2]);
    if (!len) return 0;
    int32_t direction[3];
    for (int axis = 0; axis < 3; axis++) direction[axis] = (int32_t)((int64_t)delta[axis] * 65536 / len);
    const int32_t rise = abs(direction[1]);
    const int32_t ext = (int32_t)(((int64_t)rise * height + 32768) >> 16) +
                        (int32_t)(((int64_t)(65536 - rise) * radius + 32768) >> 16);
    for (int axis = 0; axis < 3; axis++) end[axis] = (int32_t)(((int64_t)(len + ext) * direction[axis] + 32768) >> 16);
    return ext;
}

int msim_can_move(const msim *s, float x0, float z0, float x, float z, float y, float dy, float H, float R)
{
    /* engine 0x1000b5e0 (DOS 0x1fca0) for a unit's move (x0, y + H, z0) -> (x, y + dy + H, z), its centre: the new
     * centre against the type 6 spheres (0x1000be60), then the segment from the old centre to the new one extended along
     * the move by (1 - |u.y|) x R + |u.y| x H (0x1000b7b9, u its unit direction; walking: R) against the collision list
     * (0x10010530): types 0 and 1 by their world box (a box below or above the centre's height is not touched; one the
     * centre starts inside stops it at once), 2 / 7 / 5 by the faces it crosses from the front - the terrain too: any
     * face crossed refuses the move, a climbable one (normal y above cos 45) only spares the damage (msim_world_impact).
     * dy: the frame's vertical move (airborne: falling, jumping - 0x10019310 passes the whole (v + a t / 2) t; walking
     * 0). A move of nothing tests nothing. */
    float p0[3] = {x0, y + H, z0}, p1[3] = {x, y + dy + H, z}, t, n[3];
    const terrain_t *tt = (const terrain_t *)s->terrain;
    int ci;
    g_block_what = NULL;
    g_block_id = -1;
    g_hit_kind = 0;
    g_hit_dos_length = -1;
    if (!tt || !tt->co) return 1;
    if (sphere_push(s, p1, R, g_push, n, &ci)) {
        g_hit_kind = 2; g_block_id = tt->co[ci].part; g_block_what = s->world->parts[g_block_id].model_name;
        { float box[6]; cobj_now(s, &tt->co[ci], box, g_hit_at); }
        return refuse(n);
    }
    const int32_t delta[3] = {(int32_t)lrintf(x - x0), (int32_t)lrintf(dy), (int32_t)lrintf(z - z0)};
    int32_t walk_dir[3], end[3];
    const int32_t length = dos_segment_direction(delta, 0, walk_dir);
    if (!length) return 1;
    const int32_t ext = dos_move_extension(delta, (int32_t)lrintf(H), (int32_t)lrintf(R), end);
    for (int axis = 0; axis < 3; axis++) p1[axis] = p0[axis] + (float)end[axis];
    g_hit_ext = (float)ext;
    if (clist_seg(s, p0, p1, 1, &t, n, &ci, walk_dir, length + ext)) {
        g_hit_kind = 1; g_hit_t = t; g_block_id = tt->co[ci].part; g_block_what = s->world->parts[g_block_id].model_name;
        { float box[6]; cobj_now(s, &tt->co[ci], box, g_hit_at); }
        return refuse(n);
    }
    return 1;
}

float msim_ground_n(const msim *s, float x, float z, float y, float *nout)
{
    /* engine 0x10010080 over the collision list: the type 5 terrain (its quadtree, qt_ground) and the type 0 boxes (their
     * top inside their XZ extent, 0x1000d1f0); the highest surface within 10 m of y (y < h + 10 m and h - 10 m < y) wins,
     * else (while none is within) the highest below y, else 0. The engine asks with the unit's CENTRE height (object
     * +0x54 = the feet + H: 0x10019b33 / 0x10019dbf) */
    const terrain_t *t = s ? (const terrain_t *)s->terrain : NULL;
    static const float UP[3] = {0, 1, 0};
    float win = -3.4e38f, below = -3.4e38f;
    const float *nwin = UP, *nbelow = UP;
    int cand[4096], nc, k;
    if (nout) memcpy(nout, UP, sizeof UP);
    if (!t || !t->co) return 0.0f;
    nc = clist_near(s, x, z, x, z, cand, 4096);
    for (k = 0; k < nc; k++) {
        const cobj_t *c = &t->co[cand[k]];
        const float *ny = UP;
        float h, box[6], sph[4];
        if (c->type == 5) {
            const float *pn = NULL;
            if ((s->world && s->world->parts[c->part].hidden) || !qt_ground(t, c->root, x, z, &h, &pn)) continue;
            if (pn) ny = pn;
        } else if (c->type == 0) {
            if (!cobj_now(s, c, box, sph) || x < box[0] || x > box[1] || z < box[4] || z > box[5]) continue;
            h = box[3];
        } else continue;
        if (win == -3.4e38f && h < y && h > below) { below = h; nbelow = ny; }
        if (y < h + 1000.0f && h - 1000.0f < y && h > win) { win = h; nwin = ny; }
    }
    if (win > -3.4e38f) { if (nout) memcpy(nout, nwin, sizeof UP); return win; }
    if (below > -3.4e38f) { if (nout) memcpy(nout, nbelow, sizeof UP); return below; }
    return 0.0f;
}

static void part_vertex(const mech3d_part *p, const wtb_vertex *v, float out[3]);
static void buildings_init(msim *s, const mech3d *w)
{
    int i, k, q;
    int team_all[64];   /* the scene's STAR entries {u32 team, u32 alliance, name[16]} (0x10042d40: DAT_101e0170[team] = alliance) */
    free(s->bld); s->bld = NULL; s->bld_count = 0;
    if (!s->arch) return;
    memset(team_all, 0, sizeof team_all);
    {
        prj_record r;
        bwd_chunk *c;
        int n;
        if (s->scene[0] && prj_read_named(s->arch, "BWD", s->scene, &r) == PRJ_OK) {
            n = bwd_chunks(r.data, r.size, NULL, 0);
            if (n > 0 && (c = calloc((size_t)n, sizeof *c))) {
                bwd_chunks(r.data, r.size, c, n);
                for (k = 0; k < n; k++)
                    if (strcmp(c[k].tag, "STAR") == 0)
                        for (q = 0; (size_t)(q + 1) * 24 <= c[k].size; q++) {
                            const uint8_t *e = c[k].data + q * 24;
                            uint32_t tm = (uint32_t)e[0] | (uint32_t)e[1] << 8 | (uint32_t)e[2] << 16 | (uint32_t)e[3] << 24;
                            if (tm < 64) team_all[tm] = (int)((uint32_t)e[4] | (uint32_t)e[5] << 8 | (uint32_t)e[6] << 16 | (uint32_t)e[7] << 24);
                        }
                free(c);
            }
            prj_record_free(&r);
        }
    }
    for (i = 0; i < w->part_count; i++) {
        prj_record r;
        bwd_chunk *c;
        int n, seen = 0, affl = -1;   /* 0x1003de10: an AFFL chunk sets the team of the GT records after it (-1 none) */
        if (!w->parts[i].rec[0]) continue;
        for (k = 0; k < i && !seen; k++) if (strcmp(w->parts[k].rec, w->parts[i].rec) == 0) seen = 1;
        if (seen || prj_read_named(s->arch, "BWD", w->parts[i].rec, &r) != PRJ_OK) continue;
        n = bwd_chunks(r.data, r.size, NULL, 0);
        if (n > 0 && (c = calloc((size_t)n, sizeof *c))) {
            bwd_chunks(r.data, r.size, c, n);
            for (k = 0; k < n; k++) {
                const uint8_t *d = c[k].data;
                int a, b, hp, ia = -1, ib = -1;
                if (strcmp(c[k].tag, "AFFL") == 0 && c[k].size >= 4) { affl = (int32_t)((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24); continue; }
                if (strcmp(c[k].tag, "GT") != 0 || c[k].size < 68) continue;
                a = (int16_t)(d[0] | d[1] << 8); b = (int16_t)(d[2] | d[3] << 8); hp = (int16_t)(d[16] | d[17] << 8);
                for (q = 0; q < w->part_count; q++)   /* (every thing's objects for the satellite map's colours: 0x2b5e0) */
                    if ((w->parts[q].obj_index == a || (b >= 0 && w->parts[q].obj_index == b)) && strcmp(w->parts[q].rec, w->parts[i].rec) == 0)
                        w->parts[q].gt_side = 1 + (affl < 0 || affl >= 64 ? 2 : team_all[affl]);
                if (((d[20] | d[21] << 8) & 0x8000) && (d[18] & 0xf0) != 0x70)   /* a debris node (0x10025450 / 0x10015530) */
                    for (q = 0; q < w->part_count; q++)
                        if (w->parts[q].obj_index == a && strcmp(w->parts[q].rec, w->parts[i].rec) == 0) w->parts[q].gt_debris = 1;
                /* 0x10046c20 takes no damage at 0 hit points or with flag 0x0004 (+20, the runtime "destroyed" bit);
                 * flag 0x0400 (dropships, gunships, spheres) is only a type selector, not tested there */
                /* things that take no damage (0 hit points, or flag 4) stay when they have a class: the objective nodes
                 * attach them (0x1003ff60) - an indestructible protect target never fails, a scan target is inspected */
                if ((hp <= 0 || (d[20] & 0x04)) && !(d[18] | d[19])) continue;
                for (q = 0; q < w->part_count; q++)
                    if (strcmp(w->parts[q].rec, w->parts[i].rec) == 0) {
                        if (w->parts[q].obj_index == a) ia = q;
                        if (w->parts[q].obj_index == b) ib = q;
                    }
                if (ia < 0) continue;
                {
                    struct msim_building *g = realloc(s->bld, (size_t)(s->bld_count + 1) * sizeof *g);
                    if (!g) break;
                    s->bld = g;
                    g = &s->bld[s->bld_count++];
                    g->intact = ia; g->destroyed = ib; g->hp = (hp <= 0 || (d[20] & 0x04)) ? 0x7fffffff : hp; g->inspected = 0;
                    g->type = d[18] | d[19] << 8;   /* +18: the thing's class bits (0x1003ddf0 widens them) */
                    g->flags = d[20] | d[21] << 8;   /* +20: the thing record's flags word (0x1003eb97): targeting 0x400 / 0x800 / 0x1000 (0x1001d2d0) */
                    g->side = affl < 0 || affl >= 64 ? 2 : team_all[affl];   /* 0x10019060: no team -> 2, else the team's alliance */
                    {   /* broad phase: the intact model's world box */
                        const mech3d_part *pp = &w->parts[ia];
                        int v, j;
                        for (j = 0; j < 3; j++) { g->mn[j] = 1e30f; g->mx[j] = -1e30f; }
                        if (pp->model.object_count > 0)
                            for (v = 0; v < pp->model.objects[0].vert_count; v++) {
                                float q3[3];
                                part_vertex(pp, &pp->model.objects[0].verts[v], q3);
                                for (j = 0; j < 3; j++) { if (q3[j] < g->mn[j]) g->mn[j] = q3[j]; if (q3[j] > g->mx[j]) g->mx[j] = q3[j]; }
                            }
                    }
                    snprintf(g->name, sizeof g->name, "%.22s", (const char *)d + 24);
                    snprintf(g->sub, sizeof g->sub, "%.22s", (const char *)d + 46);
                }
            }
            free(c);
        }
        prj_record_free(&r);
    }
}

/* the engine's collision-list insertion order (msim clist_seq): the loader 0x1003de10 handles a record's chunks in
 * order and an INCL (0x10042c60) loads the included record there and then (depth first); an OBJ outside any BLK..ENDB
 * block is created at once (0x10043270 -> 0x1000db80 / 0x1000ffd0 -> 0x1000dc60: the entry goes to the HEAD of the
 * list), one inside a block (BLK 0x10024ba0 sets the block DAT_1024dac8) is only registered in the thing table
 * (0x10024aa0) and created after the load, table entry by entry (0x10008ccf -> 0x10024fe0 -> 0x10025450 - the destroyed
 * variants, flagged 0x800, wait for their swap). So the list runs from the last object created to the first. */
static void corder_visit(const bwd_mission *m, const char *name, int *done, int *depth, int pass, int *seq, const mech3d *w, int *out)
{
    int r, k;
    for (r = 0; r < m->record_count; r++) if (strcasecmp(m->records[r].name, name) == 0) break;
    if (r == m->record_count || done[r] == pass) return;
    done[r] = pass;
    for (k = 0; k < m->records[r].chunk_count; k++) {
        const bwd_chunk *c = &m->records[r].chunks[k];
        if (strcmp(c->tag, "BLK") == 0) (*depth)++;
        else if (strcmp(c->tag, "ENDB") == 0) { if (*depth > 0) (*depth)--; }
        else if (strcmp(c->tag, "INCL") == 0) {
            uint16_t id;
            char nm[11];
            if (bwd_incl(c, &id, nm) == 0) corder_visit(m, nm, done, depth, pass, seq, w, out);
        } else if (strcmp(c->tag, "OBJ") == 0) {
            bwd_obj o;
            int q;
            if (bwd_obj_decode(c, &o) != 0 || (*depth > 0) != (pass == 2)) continue;
            ++*seq;
            for (q = 0; q < w->part_count; q++)
                if (w->parts[q].obj_index == o.index && strcasecmp(w->parts[q].rec, m->records[r].name) == 0 && !out[q]) out[q] = *seq;
        }
    }
}
static void clist_order(msim *s, const mech3d *w)
{
    bwd_mission m;
    int *done, depth, pass, seq = 0;
    free(s->clist_seq);
    s->clist_seq = calloc((size_t)(w->part_count > 0 ? w->part_count : 1), sizeof *s->clist_seq);
    s->clist_seq_n = s->clist_seq ? w->part_count : 0;
    s->clist_next = 0;
    if (!s->clist_seq || !s->arch || !s->scene[0] || bwd_mission_load(s->arch, s->scene, &m) != 0) return;
    if ((done = calloc((size_t)(m.record_count > 0 ? m.record_count : 1), sizeof *done))) {
        for (pass = 1; pass <= 2; pass++) { depth = 0; corder_visit(&m, s->scene, done, &depth, pass, &seq, w, s->clist_seq); if (pass == 1) s->clist_split = seq; }   /* outside, then inside blocks */
        free(done);
    }
    s->clist_next = seq;
    if (getenv("MW2_CLIST_TRACE")) {   /* TEST ONLY: the insertion order found */
        int q, z = 0;
        for (q = 0; q < w->part_count; q++) z += s->clist_seq[q] == 0;
        fprintf(stderr, "clist order %s: %d parts, %d objects seen, %d parts unplaced\n", s->scene, w->part_count, seq, z);
    }
    bwd_mission_free(&m);
}

void msim_set_world(msim *s, const mech3d *world)
{
    if (s->world != world || s->clist_seq_n != world->part_count) clist_order(s, world);
    if (s->world != world) {
        /* path tasks first: the carried parts are flagged `moving` and kept out of the static lists below */
        world3d_paths_free(s->paths);
        s->paths = s->arch && s->scene[0] ? world3d_paths_load(s->arch, s->scene, (mech3d *)world) : NULL;
        buildings_init(s, world);
    }
    terrain_free((terrain_t *)s->terrain);
    s->terrain = terrain_build(world, s->clist_seq, s->clist_seq_n);
    if (getenv("MW2_CLIST_TRACE") && s->terrain && ((terrain_t *)s->terrain)->nco > 0) {   /* TEST ONLY: the list's head */
        const terrain_t *tt = (const terrain_t *)s->terrain;
        int q;
        fprintf(stderr, "clist head at %.2fs:", s->now / 1000.0);
        for (q = 0; q < tt->nco && q < 3; q++)
            fprintf(stderr, " %s(%s/%d seq %d)", world->parts[tt->co[q].part].model_name, world->parts[tt->co[q].part].rec, world->parts[tt->co[q].part].obj_index,
                    s->clist_seq && tt->co[q].part < s->clist_seq_n ? s->clist_seq[tt->co[q].part] : -1);
        fprintf(stderr, " of %d\n", tt->nco);
    }
    int i, k;
    if (s->terrain) {
        terrain_t *tt = (terrain_t *)s->terrain;
        tt->thing_of = malloc((size_t)(world->part_count > 0 ? world->part_count : 1) * sizeof *tt->thing_of);
        for (i = 0; tt->thing_of && i < world->part_count; i++) tt->thing_of[i] = -1;
        for (i = 0; tt->thing_of && i < s->bld_count; i++) if (s->bld[i].intact >= 0 && s->bld[i].intact < world->part_count) tt->thing_of[s->bld[i].intact] = i;
    }
    free(s->obstacles);
    free(s->obstacle_part);
    s->world = world;
    s->obstacles = calloc((size_t)(world->part_count ? world->part_count : 1), sizeof *s->obstacles);
    s->obstacle_part = calloc((size_t)(world->part_count ? world->part_count : 1), sizeof *s->obstacle_part);
    s->obstacle_count = 0;
    if (!s->obstacles || !s->obstacle_part) return;
    for (i = 0; i < world->part_count; i++) {
        const mech3d_part *p = &world->parts[i];
        const wtb_object *o;
        float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f}, top = -1e30f;
        if (p->model.object_count < 1 || p->hidden || p->moving) continue;   /* carried parts: not a fixed footprint */
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            float w[3];
            part_vertex(p, &o->verts[k], w);
            if (w[0] < mn[0]) mn[0] = w[0];
            if (w[0] > mx[0]) mx[0] = w[0];
            if (w[2] < mn[1]) mn[1] = w[2];
            if (w[2] > mx[1]) mx[1] = w[2];
            if (w[1] > top) top = w[1];
        }
        /* candidates: anything reaching probe height (2 m), excluding terrain-sized objects (> 300 m) */
        if (top < 200.0f || mx[0] - mn[0] > 30000.0f || mx[1] - mn[1] > 30000.0f) continue;
        s->obstacle_part[s->obstacle_count] = i;
        s->obstacles[s->obstacle_count][0] = mn[0]; s->obstacles[s->obstacle_count][1] = mx[0];
        s->obstacles[s->obstacle_count][2] = mn[1]; s->obstacles[s->obstacle_count][3] = mx[1];
        s->obstacle_count++;
    }
    for (i = 0; i < world->part_count; i++) {   /* moving parts in the collision list: footprints refreshed every step */
        const mech3d_part *p = &world->parts[i];
        if (!p->moving || p->hidden || p->model.object_count < 1 || p->coll < 0 || p->coll > 9 || p->coll == 4 || p->coll == 5) continue;
        s->obstacle_part[s->obstacle_count] = i;
        s->obstacles[s->obstacle_count][0] = s->obstacles[s->obstacle_count][1] = -1e30f;
        s->obstacles[s->obstacle_count][2] = s->obstacles[s->obstacle_count][3] = -1e30f;
        s->obstacle_count++;
    }
    mov_refresh(s);
}


/* engine 0x100201c0: probe ahead at 0, 26.6, 45, 63.4 degrees toward the avoid side; each blocked
 * probe adds 204.8 turn; deflecting drops throttle to 1/4; re-checked every 90 / 181 ticks */
/* One probe (0x100204e0 -> 0x100103e0): a ray at the unit's centre height (object +0x54) from its centre - or, for the
 * check back toward the goal, from its side R - 1 cm out (0x100204e0 param 6) - against the whole collision list: the
 * NEAREST hit of the world entries (the terrain pieces too, whatever their size; type 6 spheres too) and the other
 * units' pieces (spheres; the unit's own skipped).
 * Returns 0 none, 1 an entry, 2 a unit; *climb: 0x100204b0 - an entry whose type has a ground handler (0 / 5, column 2
 * of 0x1024b3a8, 0x100102c0) hit on a face with normal y above 0.766 (0x3f441892), or of class 0x50; (*ox, *oz) the
 * thing's centre (its bounding sphere +0x34 / the unit), which 0x10020670 turns away from */
/* a unit piece's bounding sphere in the world as posed (0x10029c10: the model's centre +0x28 - its vertex box's middle -
 * through the world matrix, the radius +0x40 the farthest vertex from it); 0 for a part without vertices */
static int piece_sphere(const mech3d_part *p, float sph[4])
{
    const wtb_object *o;
    float mn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, mx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, r2 = 0;
    wtb_vertex c;
    int k, j;
    if (p->model.object_count < 1 || (o = &p->model.objects[0])->vert_count < 1) return 0;
    for (k = 0; k < o->vert_count; k++) {
        const float v[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
        for (j = 0; j < 3; j++) { if (v[j] < mn[j]) mn[j] = v[j]; if (v[j] > mx[j]) mx[j] = v[j]; }
    }
    for (k = 0; k < o->vert_count; k++) {
        float dx = (float)o->verts[k].x - (mn[0] + mx[0]) * 0.5f, dy = (float)o->verts[k].y - (mn[1] + mx[1]) * 0.5f, dz = (float)o->verts[k].z - (mn[2] + mx[2]) * 0.5f;
        if (dx * dx + dy * dy + dz * dz > r2) r2 = dx * dx + dy * dy + dz * dz;
    }
    memset(&c, 0, sizeof c);
    c.x = (int32_t)lrintf((mn[0] + mx[0]) * 0.5f); c.y = (int32_t)lrintf((mn[1] + mx[1]) * 0.5f); c.z = (int32_t)lrintf((mn[2] + mx[2]) * 0.5f);
    part_vertex(p, &c, sph);
    sph[3] = sqrtf(r2);
    return 1;
}

static int32_t dos_piece_sphere(const mech3d_part *part, int32_t centre[3])
{
    const int32_t *sphere = part->dos_sphere;
    if (sphere[3] <= 0) return 0;
    const wtb_vertex local = {.x = sphere[0], .y = sphere[1], .z = sphere[2]};
    float world[3];
    part_vertex(part, &local, world);
    for (int axis = 0; axis < 3; axis++) centre[axis] = (int32_t)floorf(world[axis] + 0.5f);
    return sphere[3];
}

/* GBL 0x1c640's result for unit pieces of type 6. Entry zero keeps the original end. */
static int32_t dos_hull_entry(const mech3d *m, const int32_t start[3], const int32_t delta[3],
                              int32_t length, unsigned gone, int *group, int *node)
{
    int32_t best = INT32_MAX;
    for (int i = m->part_count - 1; i >= 0; i--) {
        const mech3d_part *p = &m->parts[i];
        if (p->hidden || !p->objl || mech3d_fly_loc(m, i, gone)) continue;
        int32_t centre[3];
        const int32_t radius = dos_piece_sphere(p, centre);
        if (!radius) continue;
        const int32_t entry = dos_sphere_entry(start, delta, length, centre, radius);
        if (entry >= best) continue;
        const int32_t end = entry ? entry : length;
        if (end >= best) continue;
        best = end;
        *group = p->group;
        if (node) *node = p->node;
    }
    return best;
}

static int projectile_hull_hit(const mech3d *m, const float o[3], const float d[3],
                            unsigned gone, float *t, int *group, int *node, float contact[3])
{
    int32_t start[3], delta[3], dir[3];
    for (int i = 0; i < 3; i++) {
        start[i] = (int32_t)lrintf(o[i]);
        delta[i] = (int32_t)lrintf(o[i] + d[i]) - start[i];
    }
    const int32_t length = dos_segment_direction(delta, 1, dir);
    if (length <= 0) return 0;
    const int32_t best = dos_hull_entry(m, start, delta, length, gone, group, node);
    if (best == INT32_MAX) return 0;
    for (int axis = 0; axis < 3; axis++) {
        const int32_t offset = best != length ? (int32_t)projectile_mul_round(best, dir[axis]) : delta[axis];
        contact[axis] = (float)(start[axis] + offset);
    }
    *t = (float)best / (float)length;
    return 1;
}

static int32_t debris_entry(const msim *s, const int32_t start[3], const int32_t delta[3],
                            int32_t length, int *hit)
{
    int32_t best = INT32_MAX;
    *hit = -1;
    for (int i = s->debris_count - 1; i >= 0; i--) {
        const msim_debris *d = &s->debris[i];
        if (d->kind < 2 || d->sphere[3] <= 0) continue;
        int32_t centre[3];
        debris_centre(d, centre);
        const int32_t entry = dos_sphere_entry(start, delta, length, centre, d->sphere[3]);
        const int32_t end = entry ? entry : length;
        if (end >= best) continue;
        *hit = i;
        best = end;
    }
    return best;
}

static int shot_debris(const msim *s, const float o[3], const float dv[3], float *nearest, float contact[3])
{
    if (!s->debris_count) return -1;
    int32_t start[3], delta[3], direction[3];
    for (int axis = 0; axis < 3; axis++) {
        start[axis] = (int32_t)lrintf(o[axis]);
        delta[axis] = (int32_t)lrintf(o[axis] + dv[axis]) - start[axis];
    }
    const int32_t length = dos_segment_direction(delta, 1, direction);
    if (length <= 0) return -1;
    int hit;
    const int32_t best = debris_entry(s, start, delta, length, &hit);
    if (hit < 0 || (float)best / (float)length >= *nearest) return -1;
    *nearest = (float)best / (float)length;
    for (int axis = 0; axis < 3; axis++) {
        const int32_t offset = best != length ? (int32_t)projectile_mul_round(best, direction[axis]) : delta[axis];
        contact[axis] = (float)(start[axis] + offset);
    }
    return hit;
}

static int probe_engine(const msim *s, int self, const float p0[3], const float p1[3], int *climb, float *ox, float *oz)
{
    return probe_engine_ex(s, self, p0, p1, 0, climb, ox, oz);
}

/* dos: the DOS broad phase for scenery and integer sphere tests for unit pieces */
static int probe_unit_hit;   /* the unit the last probe_engine_ex stopped at (hit 2): -1 the player, an actor; -2 none */
static int probe_entry_hit;  /* the collision entry the last probe_engine_ex stopped at (hit 1); -1 none */
static int probe_engine_ex(const msim *s, int self, const float p0[3], const float p1[3], int dos, int *climb, float *ox, float *oz)
{
    const terrain_t *t = (const terrain_t *)s->terrain;
    float tt = 3.4e38f, n[3] = {0, 1, 0}, dx = p1[0] - p0[0], dz = p1[2] - p0[2], l2 = dx * dx + dz * dz, len = sqrtf(l2);
    int ci, hit = 0, k;
    *climb = 0;
    probe_unit_hit = -2;
    probe_entry_hit = -1;
    if (t && clist_seg(s, p0, p1, dos ? 2 : 0, &tt, n, &ci, NULL, 0)) {
        const cobj_t *c = &t->co[ci];
        float box[6], sph[4];
        hit = 1;
        probe_entry_hit = ci;
        *climb = ((c->type == 0 || c->type == 5) && n[1] > 0.7660444f) || (s->world->parts[c->part].objtype & 0xf0) == 0x50;
        cobj_now(s, c, box, sph);
        *ox = sph[0]; *oz = sph[2];
        if (getenv("MW2_PROBE_TRACE")) fprintf(stderr, "probe %.2fs actor %d: world part %d %s type %d climb %d sph %.0f,%.0f,%.0f r %.0f at %.0f\n", s->now / 1000.0, self, c->part, s->world->parts[c->part].model_name, c->type, *climb, sph[0], sph[1], sph[2], sph[3], tt);   /* TEST ONLY */
    }
    if (len > 0 || (dos && p0[1] != p1[1])) {   /* the units: their collision pieces in the same list - each piece a type 6 sphere (the unit's LOD objects,
                      * 0x10026430 -> 0x1000ffd0(6); DUMMY nodes, class 0x70, are left out), the probe's own unit skipped by
                      * its id (object +0x14); a sphere entered nearer wins (0x10029db0 -> 0x100107b0: a start inside hits at
                      * 10 cm). Destroyed units keep their pieces (only blown-off parts leave, 0x100156f0 -> 0x10015be0) */
        eseg_t g0;
        eseg_set(&g0, p0, p1);
        int32_t start[3], delta[3], length = 0;
        if (dos) {
            for (int axis = 0; axis < 3; axis++) {
                start[axis] = (int32_t)lrintf(p0[axis]);
                delta[axis] = (int32_t)lrintf(p1[axis]) - start[axis];
            }
            length = approx_len3_dos(delta[0], delta[1], delta[2]);
        }
        for (k = -1; k < s->actor_count; k++) {
            const mech3d *mq;
            int q;
            if (k == self) continue;
            unsigned fly;
            if (k < 0) { if (!s->pl_mech_ok || msim_wreck_scattered(s, k)) continue; mq = s->pl_pit_ok && s->player_cockpit ? &s->pl_pit : &s->pl_mech; }
            else { if (s->scattered && s->scattered[k]) continue; mq = msim_unit_hull(s, k); }   /* blown apart: out of the list (0x20d60) */
            fly = s->fly_seen ? s->fly_seen[k + 1] : 0;   /* blown-off locations' pieces have left the list (0x10015be0 / 0x2c280) */
            for (q = 0; q < mq->part_count; q++) {
                const int part = dos ? mq->part_count - q - 1 : q;
                const mech3d_part *pp = &mq->parts[part];
                float sph[4], e, hl;
                if (pp->hidden || !pp->objl || (fly && mech3d_fly_loc(mq, part, fly))) continue;
                if (dos) {
                    int32_t centre[3];
                    const int32_t radius = dos_piece_sphere(pp, centre);
                    if (!radius) continue;
                    const int32_t entry = dos_sphere_entry(start, delta, length, centre, radius);
                    if (entry == INT32_MAX) continue;
                    for (int axis = 0; axis < 3; axis++) sph[axis] = (float)centre[axis];
                    sph[3] = (float)radius;
                    /* Keep the same distance scale as the scenery trace. */
                    e = (float)entry * g0.len / (float)length;
                } else {
                    if (!piece_sphere(pp, sph)) continue;
                    e = eseg_sphere(sph, &g0);
                }
                hl = e > 0.0f ? e : g0.len;   /* 0x100107b0: the end stays when the entry is 0 */
                if (!(e < tt) || !(hl < tt)) continue;
                tt = hl;
                hit = 2;
                /* The cockpit pieces have class 0x50. 0x2dfd3 lets the
                 * avoidance ray stop at them without steering around them. */
                *climb = dos && k == -1 && s->pl_pit_ok && s->player_cockpit;
                *ox = sph[0]; *oz = sph[2]; probe_unit_hit = k; probe_entry_hit = -1;
                if (getenv("MW2_PROBE_TRACE")) fprintf(stderr, "probe %.2fs actor %d: unit %d piece %s r %.0f at %.0f of %.0f\n", s->now / 1000.0, self, k, pp->model_name, sph[3], hl, g0.len);   /* TEST ONLY */
            }
        }
        if (dos && length > 0 && s->debris_count) {
            int debris;
            const int32_t entry = debris_entry(s, start, delta, length, &debris);
            if (debris >= 0 && (float)entry * g0.len / (float)length < tt) {
                /* Class 0x50 stops the probe, but it is passable to a walker. */
                int32_t centre[3];
                debris_centre(&s->debris[debris], centre);
                hit = 3;
                *climb = 1;
                *ox = (float)centre[0];
                *oz = (float)centre[2];
                probe_unit_hit = -2;
                probe_entry_hit = -1;
            }
        }
    }
    return hit;
}

/* GBL 0x2e450(unit, y): the line from the unit's x / z at height y to its target's position (+0xc8..+0xd0, the object's:
 * feet + centre height) through the collision list (0x1da90 / 0x1c640): clear when it meets nothing, or when the object
 * it meets first is the target itself */
static int jump_line_clear(const msim *s, int i, int who, float y, const float to[3])
{
    float p0[3] = {(float)s->actors[i].mech.origin[0], y, (float)s->actors[i].mech.origin[2]}, ox, oz;
    int climb, hit = probe_engine_ex(s, i, p0, to, 1, &climb, &ox, &oz);
    return !hit || (hit == 2 && probe_unit_hit == who);
}
static int scenery_is_target(const msim *s, int part, int thing)
{
    const terrain_t *t = s->terrain;
    if (thing < 0 || thing >= s->bld_count) return 0;
    return part == s->bld[thing].intact ||
           (t && t->thing_of && part >= 0 && part < t->nparts && t->thing_of[part] == thing);
}

/* GBL 0x2c2ae adds one turn before taking the signed remainder. */
static int fire_sector_open(int32_t heading, int32_t twist, int32_t bearing)
{
    const int32_t angle = (heading + twist - bearing + 0x1680000) % 0x1680000;
    return angle <= 0x5a0000 || angle >= 0x10e0000;
}

/* Pilots through level 4 use the nearest hit on a single centre-to-centre
 * line (GBL 0x2c2a0). The shot is clear when the line reaches its target. */
static int fire_line_blocked(const msim *s, int i, int who, int thing, const float to[3])
{
    const world_actor *actor = &s->actors[i];
    if (actor->ai_level > 4) return 0;
    const terrain_t *t = (const terrain_t *)s->terrain;
    float p0[3] = {(float)actor->mech.origin[0], msim_unit_centre_y(s, i), (float)actor->mech.origin[2]}, ox, oz;
    const float twist = s->minds && s->ai_ok ? s->minds[i].twist : 0.0f;
    const int32_t bearing = dos_atan2((int32_t)lrintf(to[0] - p0[0]), (int32_t)lrintf(to[2] - p0[2]));
    if (!fire_sector_open((int32_t)lrintf(actor->mech.heading * 65536.0f),
                          (int32_t)lrintf(twist * 65536.0f), bearing))
        return 1;
    int climb, part;
    const int hit = probe_engine_ex(s, i, p0, to, 1, &climb, &ox, &oz);
    if (hit == 2) return probe_unit_hit != who;
    if (hit == 3) return 1;
    if (hit != 1 || probe_entry_hit < 0 || !t) return 0;
    part = t->co[probe_entry_hit].part;
    if (scenery_is_target(s, part, thing)) return 0;
    if (getenv("MW2_LOS_TRACE")) fprintf(stderr, "los: %.2fs actor %d held by %s\n", s->now / 1000.0, i, s->world->parts[part].model_name);   /* TEST ONLY */
    return 1;
}

int msim_test_probe(const msim *s, const float p0[3], const float p1[3], float *ox, float *oz)   /* TEST ONLY */
{
    int climb;
    return probe_engine(s, -2, p0, p1, &climb, ox, oz);
}

/* 0x2e360 turns away from the collision entry's centre. At exactly
 * 180 degrees the signed result determines the side. */
static int avoid_turn_side(int32_t dx, int32_t dz, int32_t heading)
{
    int32_t angle = dos_atan2(dx, dz) - heading;
    if (angle > 0xb40000) angle -= 0x1680000;
    else if (angle < -0xb40000) angle += 0x1680000;
    return angle < 0 ? 1 : -1;
}

/* GBL 0x2deea stores a 16.16 speed factor, then floors the probe length. */
static int32_t avoid_probe_length(int32_t vx, int32_t vz, int mech)
{
    const int32_t speed = approx_len3_dos(vx, 0, vz);
    int32_t factor = (int32_t)((int64_t)speed * 65536 / 500000);
    if (!mech) factor >>= 1;
    if (factor < 0x4ccc) factor = 0x4ccc;
    return (int32_t)((int64_t)factor * 5000 >> 16);
}

/* GBL 0x2e230 builds both endpoints from the unit origin, with an optional offset to the start. */
static void avoid_probe_points(const float origin[3], int32_t heading, int32_t length,
                               int side, int step, int32_t rim, float from[3], float to[3])
{
    const int sign = side < 0 ? -1 : 1;
    const int32_t x_divisor[4] = {0, 2, 1, 1}, z_divisor[4] = {1, 1, 1, 2};
    const int32_t x = x_divisor[step] ? sign * (length / x_divisor[step]) : 0;
    const int32_t z = length / z_divisor[step];
    const int64_t c = dos_cos(heading), sn = dos_sin(heading);
    const float ox = (float)lrintf(origin[0]), oz = (float)lrintf(origin[2]);
    from[0] = ox + (float)dos_r29(c * sign * rim);
    from[1] = to[1] = (float)lrintf(origin[1]);
    from[2] = oz + (float)dos_r29(-sn * sign * rim);
    to[0] = ox + (float)dos_r29(c * x + sn * z);
    to[2] = oz + (float)dos_r29(c * z - sn * x);
}

static void avoid_obstacles(msim *s, int i, ai_mind *m, float goal_bearing, float previous_turn, float previous_throttle)
{
    world_actor *ac = &s->actors[i];
    float x = (float)ac->mech.origin[0], z = (float)ac->mech.origin[2], accum = 0;
    const int32_t heading = (int32_t)lrintf(ac->mech.heading * 65536.0f);
    int step, side = s->avoid_side[i];
    /* GBL 0x2de80 runs before the new steering and throttle are written.
     * While there is a remembered obstacle, the current inputs hold until
     * the next scan. A manoeuvre or rule can change those inputs in between. */
    if (m->reverse || ac->speed <= 0.0f || s->units[i].immobile) return;
    if (side == 0 && previous_throttle <= 0.0f) return;
    const int32_t now = sim_ticks(s);
    if (now < s->avoid_next[i]) {
        if (side != 0) { m->turn = previous_turn; m->throttle = previous_throttle; }
        return;
    }
    if (side == 0) {
        const float yaw = ac->mech.heading * 3.14159265f / 180.0f;
        const float across = s->across ? s->across[i] : 0.0f;
        const float unit_scale = 65536.0f / 182.0f;
        const int32_t vx = (int32_t)lrintf((sinf(yaw) * m->speed + cosf(yaw) * across) * unit_scale);
        const int32_t vz = (int32_t)lrintf((cosf(yaw) * m->speed - sinf(yaw) * across) * unit_scale);
        s->avoid_len[i] = avoid_probe_length(vx, vz, ac->unit_class == 1);
    }
    const int32_t length = s->avoid_len[i];
    {
        /* the probe height: the unit's position y (0x2e230: unit +0x54) - a walker's centre (the port's feet + MGEO int[0]);
         * a GBL class 2 unit's +0x54 is its MGEO int[0] itself (0x278ac -> 0x278d0), the port's fly_y: the hover limousine
         * probes at 1.75 m, not 3.5 */
        int flyer = s->fly_y && !isnan(s->fly_y[i]);
        float yc = s->units[i].y + (flyer ? 0.0f : s->centre_h ? s->centre_h[i] : 550.0f), R = s->radius ? s->radius[i] : 450.0f;
        const float origin[3] = {x, yc, z};
        for (step = 0; step < 4; step++) {
            float p0[3], p1[3], ox = 0, oz = 0;
            avoid_probe_points(origin, heading, length, side, step, 0, p0, p1);
            /* the DOS edition's probe (DOS 0x2db80 serves the AI and the player alike: 0x2df30 -> 0x1c3f0 -> 0x3a745) has the
             * DOS broad phase (dos_broad_reject) in the DOS look; the 3D editions' AI the float one (0x100201c0 ->
             * 0x100103e0 -> 0x10029db0) */
            int climb, hit = probe_engine_ex(s, i, p0, p1, 1, &climb, &ox, &oz);
            if (!hit) {
                if (step == 0 && fabsf(wrap180(goal_bearing - ac->mech.heading)) <= 1.0f) side = 0;
                if (step == 0 && side != 0) {
                    /* ahead is clear but the goal is still off to the other side: the engine probes 26.6 degrees back toward
                     * it from the unit's side (0x100201c0: 0x100204e0(-side, 1, ..): R - 1 cm out on that side) and, while
                     * that ray hits something not climbable, keeps turning away (+side x 409.6, 0x10247594) at full throttle -
                     * it follows the wall instead of steering straight back into it */
                    float q0[3], q1[3];
                    int bclimb;
                    avoid_probe_points(origin, heading, length, -side, 1, (int32_t)lrintf(R) - 1, q0, q1);
                    if (probe_engine_ex(s, i, q0, q1, 1, &bclimb, &ox, &oz) && !bclimb) accum += (float)side * 409.6f;
                }
                break;
            }
            if (climb) break;   /* 0x100204b0: a climbable / class 0x50 hit ends the scan - no turn, no wall follow */
            if (side == 0) {   /* 0x10020670: turn away from the thing hit (its centre: a terrain piece's too) */
                side = avoid_turn_side((int32_t)lrintf(ox - x), (int32_t)lrintf(oz - z),
                                       (int32_t)lrintf(ac->mech.heading * 65536.0f));
            }
            accum += (float)side * 204.8f;
        }
    }
    s->avoid_side[i] = side;
    if (accum != 0) {
        if (accum > 819.2f) accum = 819.2f;
        if (accum < -819.2f) accum = -819.2f;
        m->turn = accum;
        m->throttle = step != 0 ? 0.25f : 1.0f;
        if (ac->unit_class == 6) m->turn = m->throttle = 0;
    }
    s->avoid_next[i] = now + (side == 0 ? 182 : 91);
}

static int attack_avoid_obstacles(void *context, ai_mind *mind, float bearing, float turn, float throttle)
{
    const struct attack_avoid_ctx *c = context;
    msim *s = c->sim;
    if (s->avoid_next && s->avoid_side && s->avoid_len && unit_up(s, c->actor, mind))
        avoid_obstacles(s, c->actor, mind, bearing, turn, throttle);
    return s->avoid_side && s->avoid_side[c->actor] != 0;
}

/* The player's autopilot obstacle avoidance: DOS 0x2db80 (from the autopilot 0x24ca0), the same scan as the AI's
 * (avoid_obstacles, 3Dfx 0x100201c0) with the player's differences - and the DOS probe's broad phase (dos_broad_reject):
 *  - checked every 10 ticks (DAT_0009581c + 10; AI 0x5b / 0xb6); between checks it returns "+0x182 != 0": the inputs it
 *    (or the nav steering) wrote last are held;
 *  - exits at once (0) when the unit cannot move (physics +0x88 == 0), or the throttle input is 0 with no side set, or the
 *    reverse input +0x2f is set;
 *  - the probe length factor +0x18c (recomputed only while no side is set): the velocity's size as the engine's
 *    (4 max + mid + min) / 4 of |+0xf4|, 0, |+0xfc| (16.16 cm/tick), << 16 / 500000 (0x7a120), a mech (class 1) not
 *    halved, at least 0x4ccc (0.3, the compare against 19660.8 at 0x90af4); the probe x 5000 cm (0x13880000);
 *  - probes 0 / 26.6 / 45 / 63.4 degrees toward the side (table 0x96374: local (x, z) = len / (0,1), (2,1), (1,1),
 *    (1,2) through the unit object's world matrix - DOSBox: the matrix is the player's own pose, translation = +0x50 /
 *    +0x58); a probe hit that is not climbable (0x1c2e0: a ground-type entry hit on a face with normal y >= 0xc41b, or
 *    class 0x50) sets the side away from the thing hit (0x2e060) and adds side x 204.8 (0x90afc x 0.25); a free step-0
 *    probe with the bearing error to the nav within 1 degree (0x230d0 < 0x10001) clears the side; with a side set and
 *    step 0 free, the wall follow: a probe 26.6 degrees back toward the goal from the unit's side R - 1 cm out
 *    (0x2df30 param 6) that hits something not climbable adds side x 409.6 (0x90b0c);
 *  - turn clamped to +-819.2 (0x3333333), throttle input 0x100 (a quarter of full) when a probe was blocked, else the
 *    saved +0x17a (the pilot's throttle) for the wall follow; input +0xc = turn.
 * Because of the DOS broad phase the probes see an object only at contact (its sphere holding the probe's start) unless
 * its centre lies ahead in both x and z: DOSBox TNJ4 the autopilot walks straight into S_1BQDAS, is pinned ~1-2 s, turns
 * away, follows the face and resumes toward the nav */
int msim_player_avoid(msim *s, int32_t now, const float origin[3], float heading, float along, float across,
                     float throttle, int reverse, int immobile,
                      float goal_err, float saved_thr, int *wrote, float *turn, float *thr)
{
    heading = fmodf(heading, 360.0f);   /* GBL 0x27915 stores the heading modulo one turn. */
    const int32_t yaw16 = (int32_t)lrintf(heading * 65536.0f);
    const float x = origin[0], z = origin[2], R = s->player_radius;
    float accum = 0;
    int step, side = s->pav_side;
    *wrote = 0;
    if (!s->terrain || immobile || (side == 0 && throttle == 0) || reverse) return 0;
    if (now < s->pav_next) return s->pav_hit != 0;
    if (side == 0) {
        const float yaw = heading * 3.14159265f / 180.0f;
        const float unit_scale = 65536.0f / 182.0f;
        const int32_t vx = (int32_t)lrintf((sinf(yaw) * along + cosf(yaw) * across) * unit_scale);
        const int32_t vz = (int32_t)lrintf((cosf(yaw) * along - sinf(yaw) * across) * unit_scale);
        s->pav_len = avoid_probe_length(vx, vz, 1);
    }
    const int32_t length = s->pav_len;
    for (step = 0; step < 4; step++) {
        float p0[3], p1[3], ox = 0, oz = 0;
        avoid_probe_points(origin, yaw16, length, side, step, 0, p0, p1);
        int climb, hit = probe_engine_ex(s, -1, p0, p1, 1, &climb, &ox, &oz);
        if (!hit) {
            if (step == 0) {
                if (fabsf(goal_err) <= 1.0f) { s->pav_hit = 0; side = 0; }   /* on course: the side cleared */
                if (side != 0) {   /* the wall follow: 26.6 degrees back toward the goal from the side R - 1 cm out */
                    float q0[3], q1[3];
                    int bclimb;
                    avoid_probe_points(origin, yaw16, length, -side, 1, (int32_t)lrintf(R) - 1, q0, q1);
                    if (probe_engine_ex(s, -1, q0, q1, 1, &bclimb, &ox, &oz) && !bclimb) accum += (float)side * 409.6f;
                }
            }
            break;
        }
        if (climb) break;   /* 0x2dce5 */
        if (side == 0) {   /* 0x2e060: away from the thing hit; +0x182 = it */
            side = avoid_turn_side((int32_t)lrintf(ox - x), (int32_t)lrintf(oz - z), yaw16);
            s->pav_hit = 1;
        }
        accum += (float)side * 204.8f;
    }
    s->pav_side = side;
    if (accum != 0) {
        if (accum > 819.2f) accum = 819.2f;
        if (accum < -819.2f) accum = -819.2f;
        *wrote = 1; *turn = accum;
        *thr = step != 0 ? 0.25f : saved_thr;   /* 0x100 of the 0x400 full scale */
    }
    s->pav_next = now + 10;
    if (getenv("MW2_PAV_TRACE")) fprintf(stderr, "pav %.2fs side %d hit %d steps %d turn %.1f len %.0f\n", s->now / 1000.0, side, s->pav_hit, step, (double)accum, (double)length);   /* TEST ONLY */
    return accum != 0;
}

/* engine 0x10015090 (AI pilots below level 5): no fire when the line to the target hits the world */
static int los_blocked(const msim *s, float x0, float y0, float z0, float x1, float y1, float z1, int target_thing)
{
    int i;
    if (!s->world || !s->obstacle_part) return 0;
    for (i = 0; i < s->obstacle_count; i++) {
        const float *b = s->obstacles[i];
        const int part = s->obstacle_part[i];
        float lo_x = x0 < x1 ? x0 : x1, hi_x = x0 > x1 ? x0 : x1, lo_z = z0 < z1 ? z0 : z1, hi_z = z0 > z1 ? z0 : z1;
        float o3[3] = {x0, y0, z0}, d3[3] = {x1 - x0, y1 - y0, z1 - z0}, t;
        mech3d one;
        if (scenery_is_target(s, part, target_thing)) continue;
        if (b[1] < lo_x || b[0] > hi_x || b[3] < lo_z || b[2] > hi_z) continue;
        if (x0 >= b[0] && x0 <= b[1] && z0 >= b[2] && z0 <= b[3]) continue;
        memset(&one, 0, sizeof one);
        one.parts = (mech3d_part *)&s->world->parts[part];
        one.part_count = 1;
        if (seg_mech(&one, o3, d3, &t)) return 1;
    }
    return 0;
}

void msim_player_toggle_power(msim *s)
{
    /* GBL 0x4732e receives either power key and posts the requested state. */
    s->player_power_request = s->player_unit.shutdown ? 1 : -1;
}

static int player_power_step(msim *s)
{
    combat_unit *unit = &s->player_unit;
    const int request = s->player_power_request;
    if (!request || unit->destroyed) return 0;
    /* GBL 0x28690 applies manual requests after the player has moved
     * and before its weapon controller. A refused start remains pending. */
    if (request > 0) {
        if (!unit->shutdown || (unit->shutdown_pending && !unit->override)) return 0;
        unit->shutdown = unit->manual_down = 0;
        if (s->on_message) s->on_message(s->message_user, "Powering up...", 0);
    } else {
        if (unit->shutdown) return 0;
        unit->shutdown = unit->manual_down = 1;
        if (s->on_message) s->on_message(s->message_user, "Shutting down", 14);
        if (s->on_sound) {
            const float pos[3] = {s->player[0], msim_unit_centre_y(s, -1), s->player[2]};
            s->on_sound(s->shot_user, 0xf2, pos);
        }
    }
    s->player_power_request = 0;
    return request > 0;
}

void msim_end_now(msim *s)
{
    if (!s->ending) { s->ending = 1; s->player_lost = s->player_unit.destroyed; }
    s->over = 1;
    s->ended_at = s->now;
}

const char *msim_outcome_text(const msim *s)
{
    switch (s->outcome) {
    case 2: return "Mission successful";
    case 3: return "Mission failed";
    case 4: return "Mission time exceeded";
    default: return NULL;
    }
}

static void put32le(unsigned char *p, uint32_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }

int msim_write_results(const msim *s, const char *path)
{
    /* GBL 0x17300 (at the simulation's end): [0] "MW2M", [1] entries, [2] the player's table's start time (+0x04: 0x16050
     * sets it to the clock at the mission start, 0), [3] its result's time (+0x08, s; -1 none), [4] its result (+0x38: 0 none, 2 success,
     * 3 failed, 4 time exceeded); then per SHOWN node (+0x5c, toggles included) 13 ints: [0] succeeded (state 5), [1] the
     * raw priority byte (L-6), [2] armed (s, -1), [3] finished (s, -1), [4] main objective ('M'), its text at [5] copied
     * up to its NUL (a text of 32+ characters runs into the next entry, whose fields then overwrite it) */
    unsigned char b[0x9d4 + 64];
    const mtbl_table *t0 = &s->logic.tables[0];
    int i, n = 0;
    FILE *f;
    memset(b, 0, sizeof b);
    put32le(b + 0, 0x4d32574d);   /* "MW2M", as the original's file */
    put32le(b + 8, 0);
    put32le(b + 12, s->logic.table_count > 0 && s->logic.result[0] && s->logic.result_time[0] >= 0 ? (uint32_t)(s->logic.result_time[0] / 1000) : 0xffffffffu);
    put32le(b + 16, (uint32_t)s->outcome);
    for (i = 0; i < t0->node_count && 20 + (n + 1) * 52 <= 0x9d4; i++) {
        const mtbl_node *nd = &t0->nodes[i];
        unsigned char *e = b + 20 + n * 52;
        int32_t st = s->logic.started[0][i], en = s->logic.ended[0][i];
        size_t l = strlen(nd->text);
        if (!s->logic.shown[0][i]) continue;
        put32le(e, s->logic.state[0][i] == MTBL_OK);
        put32le(e + 4, (uint32_t)nd->priority);
        put32le(e + 8, st >= 0 ? (uint32_t)(st / 1000) : 0xffffffffu);
        put32le(e + 12, en >= 0 ? (uint32_t)(en / 1000) : 0xffffffffu);
        put32le(e + 16, nd->objective == 'M' ? 1u : 0u);
        if (l > (size_t)(b + sizeof b - 1 - (e + 20))) l = (size_t)(b + sizeof b - 1 - (e + 20));
        memcpy(e + 20, nd->text, l);
        e[20 + l] = 0;
        n++;
    }
    put32le(b + 4, (uint32_t)n);
    f = fopen(path, "wb");
    if (!f) return -1;
    if (fwrite(b, 1, 0x9d4, f) != 0x9d4) { fclose(f); return -1; }
    return fclose(f);
}

static void jet_flames_fallback(msim *s, const float origin[3], float heading)
{
    const float h = heading * 3.14159265f / 180.0f;
    s->fx_rot[0] = cosf(h); s->fx_rot[1] = 0; s->fx_rot[2] = sinf(h);   /* the heading's yaw (no jet nodes here) */
    s->fx_rot[3] = 0; s->fx_rot[4] = 1; s->fx_rot[5] = 0;
    s->fx_rot[6] = -sinf(h); s->fx_rot[7] = 0; s->fx_rot[8] = cosf(h);
    s->fx_rot_ok = 1;
    for (int side = -1; side <= 1; side += 2) {
        float p[3] = {origin[0] + cosf(h) * 120.0f * (float)side, origin[1] + 50.0f,
                      origin[2] - sinf(h) * 120.0f * (float)side};
        fx_start(s, FX_JET, p);
    }
    s->fx_rot_ok = 0;
}

static int jet_sound(int player, int fuel, int frame_ticks)
{
    /* 0x28f0c warns when the burn strictly crosses the quarter-tank
     * threshold. It plays the warning in place of this frame's jet sound. */
    return player && fuel < 455 && fuel + frame_ticks > 455 ? 0xde : 0xdf;
}

static void unit_jet_effects(msim *s, int i, int32_t frame_ticks)
{
    const combat_unit *unit = i < 0 ? &s->player_unit : &s->units[i];
    if (!unit->jet_on || unit->destroyed || unit->offline || unit->shutdown ||
        (!s->on_effect && !s->on_sound)) return;
    const mech3d *model = i >= 0 ? &s->actors[i].mech : s->pl_shown_ok ? &s->pl_shown : &s->pl_mech;
    const float heading = i >= 0 ? model->heading : s->player_facing;
    const float origin[3] = {i >= 0 ? (float)model->origin[0] : s->player[0], unit->y,
                             i >= 0 ? (float)model->origin[2] : s->player[2]};
    float nozzle[3];
    int mounted = 0;
    for (int slot = 6; slot <= 7; slot++) {
        if (mech3d_mount_world(model, slot, origin, heading, nozzle) != 0) continue;
        mounted = 1;
        if (!s->on_effect) continue;
        mech3d_mount_rot(model, slot, heading, s->fx_rot);
        s->fx_rot_ok = 1;
        fx_start(s, FX_JET, nozzle);
        s->fx_rot_ok = 0;
    }
    if (!mounted && s->on_effect) jet_flames_fallback(s, origin, heading);
    if (mounted && s->on_sound) {
        const int sound = jet_sound(i < 0, (int)unit->jet_fuel, frame_ticks);
        s->on_sound(s->shot_user, sound, sound == 0xde ? NULL : nozzle);
    }
}

/* the "palex" cheat (GBL 0x46530 -> 0x25680 on the target's mech): the unit dies at once, nothing blown off */
void msim_cheat_kill(msim *s, int i)
{
    if (i >= 0 && i < s->actor_count && s->armed && s->armed[i] && !s->units[i].destroyed) self_destruct(s, i);
}
