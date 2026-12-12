/* shim_ai.c - the port's ai.c with its statics reachable, for tools/audit/simdiff.py */
#include "../../src/ai.c"
int32_t shim_nav_turn(int32_t err) { return ai_nav_turn(err); }

static unsigned deadline_roll(void *context, unsigned limit) { return *(unsigned *)context % limit; }

int32_t shim_ai_fire_deadline(int32_t now, int32_t deadline, float dt, unsigned roll)
{
    ai_mind mind;
    const ai_library library = {0};
    const ai_view view = {.has_enemy = 1, .enemy_bearing = 10, .skill = 4};
    ai_init(&mind, 0);
    mind.state = AI_TARGET;
    mind.next_fire_tick = deadline;
    mind.roll = deadline_roll;
    mind.roll_context = &roll;
    ai_step(&library, &mind, &view, (int32_t)lrintf(dt * 182.0f), now);
    return mind.next_fire_tick;
}

void shim_ai_aim(int32_t yaw, int32_t pitch, int32_t out[2])
{
    ai_mind mind;
    const ai_library library = {0};
    const ai_view view = {.has_enemy = 1, .enemy_bearing = (float)yaw / 65536.0f, .enemy_elev = (float)pitch / 65536.0f};
    ai_init(&mind, 0);
    mind.state = AI_TARGET;
    mind.next_fire_tick = 2;
    ai_step(&library, &mind, &view, 1, 1);
    out[0] = (int32_t)(mind.twist_demand * 65536.0f);
    out[1] = (int32_t)(mind.pitch_demand * 65536.0f);
}

int shim_ai_rule_stack(int previous_depth, int action_code, int next)
{
    ai_mind mind;
    const ai_view view = {.has_enemy = 1};
    ai_library library = {.count = 1};
    ai_init(&mind, 0);
    mind.state = AI_TARGET;
    mind.target = 1;
    mind.counter = previous_depth;
    library.progs[0] = (ai_program){
        .state_count = 2, .states = {AI_TARGET, AI_ATTACK}, .rule_count = {1, 0},
        .rules = {{.cond = 4, .action = (uint8_t)action_code, .next_state = (uint8_t)next}},
    };
    ai_step(&library, &mind, &view, 1, 1);
    return mind.state << 8 | mind.counter;
}

static void set_assignment(ai_mind *mind, const int32_t assignment[5])
{
    mind->state = assignment[0];
    mind->tgt = assignment[1];
    mind->node_tgt = assignment[2];
    mind->target = assignment[3];
    mind->to_navref = assignment[4];
}

int shim_ai_pop(const int32_t first[5], const int32_t second[5], int push_twice, int32_t result[6])
{
    ai_mind mind;
    ai_init(&mind, 0);
    set_assignment(&mind, first);
    ai_save_assignment(&mind);
    if (push_twice) {
        set_assignment(&mind, second);
        ai_save_assignment(&mind);
    }
    mind.state = AI_ATTACK;
    mind.tgt = 50;
    mind.node_tgt = 0;
    mind.target = 1;
    mind.to_navref = 0;
    const int committed = action(&mind, &(ai_rule){.action = 3});
    result[0] = mind.state;
    result[1] = mind.tgt;
    result[2] = mind.node_tgt;
    result[3] = mind.target;
    result[4] = mind.to_navref;
    result[5] = mind.counter;
    return committed;
}

int shim_attack_open(int32_t *inputs)
{
    ai_mind mind;
    const ai_library library = {0};
    const ai_view view = {.has_enemy = 1, .enemy_dist = 25000, .enemy_bearing = 15};
    ai_init(&mind, 0);
    ai_set_class(&mind, 2, 50);
    mind.state = AI_ATTACK;
    mind.forced_man = 0;
    mind.throttle = 0.5f;
    mind.turn = 100;
    ai_step(&library, &mind, &view, 6, 200);
    inputs[0] = (int32_t)(mind.throttle * 1024.0f);
    inputs[1] = (int32_t)(mind.turn * 65536.0f);
    inputs[2] = mind.wants_fire;
    return mind.man;
}

int shim_turn_jet(int held, int standing, int avoiding, int level, int manoeuvre, int jump_man,
                  int fuel, int thrust, int32_t heat, int32_t bearing, int32_t limit)
{
    const ai_mind mind = {.turn_jet = held, .man = manoeuvre, .jump_man = jump_man};
    const ai_view view = {.height = standing ? 0.0f : 1.0f, .pilot_level = level,
                          .can_jump = fuel >= 6 && thrust != 0, .heat = (float)heat / 65536.0f,
                          .twist_limit = (float)limit / 65536.0f};
    return turn_jet_input(&mind, &view, avoiding, (float)bearing / 65536.0f);
}

void shim_attack_finish(int32_t now, int32_t deadline, int32_t distance,
                        int32_t bearing, int32_t turn, int32_t result[4])
{
    ai_mind mind;
    const ai_library library = {0};
    const ai_view view = {.has_enemy = 1, .enemy_dist = (float)distance,
                          .enemy_bearing = (float)bearing / 65536.0f};
    ai_init(&mind, 0);
    mind.state = AI_ATTACK;
    mind.man = 0;
    mind.man_deadline = deadline;
    mind.engage_range = 15000;
    mind.next_fire_tick = now + 1;
    mind.throttle = 0.25f;
    mind.turn = (float)turn / 65536.0f;
    result[0] = ai_step(&library, &mind, &view, 6, now);
    result[1] = mind.man & 0xff;
    result[2] = (int32_t)(mind.throttle * 1024.0f);
    result[3] = (int32_t)(mind.turn * 65536.0f);
}

void shim_attack_exit(int manoeuvre, int32_t result[8])
{
    ai_mind mind;
    ai_init(&mind, 0);
    mind.man = manoeuvre;
    mind.turn = 100;
    mind.wants_fire = 1;
    mind.twist_demand = 30;
    mind.pitch_demand = 12;
    mind.jet = 1;
    mind.reverse = manoeuvre == 8 || manoeuvre == 10;
    ai_leave_attack(&mind, NULL);
    result[0] = mind.man & 0xff;
    result[1] = mind.prev_man & 0xff;
    result[2] = (int32_t)(mind.turn * 65536.0f);
    result[3] = mind.wants_fire;
    result[4] = (int32_t)(mind.twist_demand * 65536.0f);
    result[5] = (int32_t)(mind.pitch_demand * 65536.0f);
    result[6] = mind.jet;
    result[7] = mind.reverse;
}

int shim_ai_follow(int leader, int reference, int32_t *throttle, int32_t *turn)
{
    ai_mind mind;
    const ai_view view = {.is_leader = leader};
    ai_library library = {.count = 1};
    ai_init(&mind, 0);
    mind.state = AI_TARGET;
    mind.target = 1;
    mind.throttle = (float)*throttle / 65536.0f;
    mind.turn = (float)*turn / 65536.0f;
    library.progs[0] = (ai_program){
        .state_count = 2, .states = {AI_TARGET, AI_FOLLOW}, .rule_count = {1, 0},
        .rules = {{.cond = 6, .next_state = AI_FOLLOW, .ref = (uint16_t)reference}},
    };
    ai_step(&library, &mind, &view, 1, 1);
    if (mind.state == AI_IDLE) ai_step(&library, &mind, &view, 1, 2);
    *throttle = (int32_t)(mind.throttle * 65536.0f);
    *turn = (int32_t)(mind.turn * 65536.0f);
    return mind.state;
}

/* the manoeuvre record ai_set_class / ai_gbl_profile give a unit: rows, first-pick range, the table's rows (9 shorts each) */
int shim_man_record(int unit_class, int tons, int gps_skill, short *rows_out, int *first)
{
    ai_mind m; int sk, lv, gf, r, k;
    ai_init(&m, 0);
    ai_gbl_profile(&m, gps_skill, &sk, &lv, &gf);
    ai_set_class(&m, unit_class, tons);
    if (!m.man_table) { for (r = 0; r < 12; r++) for (k = 0; k < 9; k++) rows_out[r * 9 + k] = MAN_TABLE[r][k];
                        for (k = 0; k < 9; k++) rows_out[12 * 9 + k] = 0; *first = 7; return 13; }
    for (r = 0; r < m.man_rows; r++) for (k = 0; k < 9; k++) rows_out[r * 9 + k] = m.man_table[r][k];
    *first = m.man_first;
    return m.man_rows;
}
/* the patrol torso sweep over a run of frames: per frame its ticks and the throttle input of the last tick; the torso
 * (degrees) after each frame */
void shim_patrol_seq(int n, const float *ticks, const float *thr, float *torso_out, int dir0, float torso0, float rem0)
{
    ai_mind m; int k;
    ai_init(&m, 0);
    m.sweep_dir = dir0; m.torso = torso0; m.sweep_ticks = rem0;
    for (k = 0; k < n; k++) { patrol_sweep(&m, thr[k], ticks[k]); torso_out[k] = m.torso; }
}
/* GBL 0x2d350's point: slot k (16-way), d cm, round (cx, cz) facing h degrees */
void shim_slot_point(float cx, float cz, float h, int k, float d, float *xz)
{ slot_point(cx, cz, h, k, d, &xz[0], &xz[1]); }
/* manoeuvre 7's start (start_manoeuvre case 7) for a unit at (sx, sz) facing h, target dist away: the point steered for */
void shim_man7(float sx, float sz, float h, float dist, unsigned seed, float *xz)
{
    ai_mind m; ai_view v;
    ai_init(&m, 0); memset(&v, 0, sizeof v);
    m.rng = seed;
    v.self_x = sx; v.self_z = sz; v.heading = h; v.enemy_dist = dist; v.enemy_x = sx + 50000.0f; v.enemy_z = sz - 30000.0f;
    start_manoeuvre(&m, &v, 7, 0);
    xz[0] = m.flank_x; xz[1] = m.flank_z;
}
/* the manoeuvre chooser's first answer for a class 1 unit (target a nav point: no jump pre-check, the table pick
 * skipped) given contact, the reverse input, +0x194 and the current manoeuvre; and the contact end rule */
int shim_contact_pick(int contact, int reverse, int jump_man, int man, int *ends)
{
    ai_mind m; ai_view v;
    ai_init(&m, 0); memset(&v, 0, sizeof v);
    m.mech_rules = 1; m.reverse = reverse; m.jump_man = jump_man; m.man = man;
    v.contact = contact; v.target_not_unit = 1;
    *ends = contact_rule(&m, &v);
    return choose_manoeuvre(&m, &v);
}

int shim_manoeuvre_landing_pick(int previous, unsigned roll, int queued, int fuel, int standing, float limit)
{
    ai_mind mind;
    const ai_view view = {.can_jump = fuel >= 6, .height = standing ? 0.0f : 1.0f,
                          .twist_limit = limit, .pilot_level = 1};
    ai_init(&mind, 0);
    ai_set_class(&mind, 1, 50);
    ai_gbl_profile(&mind, 100, NULL, NULL, NULL);
    mind.roll = deadline_roll;
    mind.roll_context = &roll;
    mind.prev_man = previous;
    mind.queue5 = queued;
    return choose_manoeuvre(&mind, &view);
}

void shim_ai_jump_phase(const int32_t state[9], int32_t result[3])
{
    ai_mind mind;
    ai_init(&mind, 0);
    unsigned roll = 1;
    mind.roll = deadline_roll;
    mind.roll_context = &roll;
    mind.man = 9;
    mind.man_phase = state[0];
    mind.man_ticks = (float)(181 + state[8]);
    mind.jet = state[1];
    const ai_view view = {.height = state[2] ? 0.0f : 1.0f, .centre_y = state[3],
                          .vertical_velocity = state[4], .jet_fuel = (float)state[5],
                          .has_jet_thrust = state[6], .can_jump = state[5] >= 6 && state[6],
                          .los_blocked_low = state[7]};
    float range = 0, distance = 0;
    int finished = 0;
    attack_manoeuvre(&mind, &view, 1, 200, &range, &distance, &finished);
    result[0] = mind.man_phase;
    result[1] = mind.jet;
    result[2] = finished;
}
/* manoeuvre 1's slot pick (flank_pick) for a bearing off the target's facing, rand(2) result r2 and the counters */
int shim_flank_pick(float rel, int r2, const int *own, const int *tgt)
{ ai_mind m; ai_init(&m, 0); return flank_pick(&m, rel, r2, own, tgt); }
