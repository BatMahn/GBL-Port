/* shim_msim.c - the port's msim.c with its statics reachable, for tools/audit/simdiff.py */
#include "../../src/msim.c"
float shim_leg_demand(float input, float spd, int player, float gain, int airborne, int autopilot, float prev)
{ return msim_leg_demand(input, spd, player, gain, airborne, autopilot, prev); }
float shim_servo(float cur, float tgt, float T, float ticks) { return drive_servo(cur, tgt, T, ticks); }
void shim_move_extension(const int32_t delta[3], int32_t height, int32_t radius, int32_t end[3])
{ dos_move_extension(delta, height, radius, end); }
void shim_target_geometry(int32_t x, int32_t y, int32_t z, int32_t out[4]) { target_geometry(x, y, z, out); }
int shim_startup_ready_at(int32_t now, unsigned delay) { return (int)startup_ready_at(now, delay); }
void shim_boot_rolls(const unsigned *limits, unsigned *rolls, int count)
{
    msim sim = {0};
    for (int i = 0; i < count; i++) rolls[i] = boot_roll(&sim, limits[i]);
}
int shim_ordered_target(int order, int target, int destroyed)
{
    world_actor actors[3] = {{.friendly = 1}, {.alliance = 1}, {.alliance = 1}};
    combat_unit units[3] = {[2] = {.destroyed = destroyed}};
    int armed[3] = {1, 1, 1}, focus[3] = {1, -2, -2};
    int orders[3] = {order}, targets[3] = {target};
    msim sim = {.actors = actors, .actor_count = 3, .units = units, .armed = armed,
                .ai_focus = focus, .cmd = orders, .cmd_target = targets};
    float ex, ez, ey, ef, eh;
    int who;
    return pick_enemy(&sim, 0, &ex, &ez, &ey, &ef, &eh, &who) ? who : -2;
}
int shim_order_thing(int order, int hp, int hidden, int result[4])
{
    world_actor actor = {.friendly = 1};
    combat_unit unit = {0};
    ai_mind mind = {.tgt = -2};
    mech3d_part part = {.pos = {1200, 300, 7000}, .hidden = hidden};
    mech3d world = {.parts = &part, .part_count = 1};
    struct msim_building building = {.hp = hp, .mn = {1100, 200, 6900}, .mx = {1300, 400, 7100}};
    int armed = 1, current = 0, target = -1;
    msim sim = {.actors = &actor, .actor_count = 1, .units = &unit, .armed = &armed,
                .minds = &mind, .cmd = &current, .cmd_target = &target,
                .world = &world, .bld = &building, .bld_count = 1};
    if (!msim_command(&sim, 1, order, MSIM_TGT_THING(0))) return 0;
    if (order == MSIM_CMD_ATTACK) {
        float ex, ez, ey, ef, eh;
        if (pick_enemy(&sim, 0, &ex, &ez, &ey, &ef, &eh, &result[0])) {
            result[1] = (int)ex; result[2] = (int)ey; result[3] = (int)ez;
        }
    } else {
        result[0] = mind.guard_n; result[1] = (int)mind.guard[0][0]; result[3] = (int)mind.guard[0][1];
    }
    return 1;
}
void shim_avoid_deadline(int now_ms, int32_t *deadline, int *side)
{
    world_actor actor = {.unit_class = 2};
    combat_unit unit = {0};
    ai_mind mind = {.throttle = 0.5f};
    float turn = 204.8f, throttle = 0.25f, length = 0.3f;
    msim sim = {.actors = &actor, .units = &unit, .actor_count = 1, .now = now_ms,
                .avoid_turn = &turn, .avoid_thr = &throttle, .avoid_next = deadline,
                .avoid_side = side, .avoid_len = &length};
    avoid_obstacles(&sim, 0, &mind, 0, mind.throttle);
}
float shim_twist_round(float cur, float demand, float T, float ticks) { return msim_twist_round(cur, demand, T, ticks); }
/* one face against one segment (eseg_poly): v = n world vertices, nrm the face normal; returns 1 and the cut end */
int shim_seg_poly(const float *v, int n, const int32_t *nrm, const float *p0, const float *p1, float *out, int projectile_step)
{
    cpoly_t c;
    eseg_t g;
    float nn[3];
    int j, a;
    c.n = n;
    for (a = 0; a < 3; a++) { c.dn[a] = nrm[a]; c.nrm[a] = (float)nrm[a] / 536870912.0f; c.mn[a] = 3.4e38f; c.mx[a] = -3.4e38f; }
    for (j = 0; j < n; j++) for (a = 0; a < 3; a++) {
        c.v[j][a] = v[j * 3 + a];
        if (c.v[j][a] < c.mn[a]) c.mn[a] = c.v[j][a];
        if (c.v[j][a] > c.mx[a]) c.mx[a] = c.v[j][a];
    }
    eseg_set(&g, p0, p1);
    g.projectile_step = projectile_step;
    if (!eseg_poly(&c, &g, nn)) return 0;
    for (a = 0; a < 3; a++) out[a] = g.e[a];
    return 1;
}

/* A projectile crosses a type 5 platform at positive elevation after it moves up 500 cm. */
float shim_shot_terrain(int moving, int type, int from_back)
{
    msim s = {0};
    mech3d_part part = {.coll = type};
    mech3d world = {.parts = &part, .part_count = 1};
    cpoly_t face = {.n = 4, .dn = {0, 1 << 29, 0},
                    .v = {{-100, 1250, -100}, {100, 1250, -100}, {100, 1250, 100}, {-100, 1250, 100}}};
    qnode_t node = {.r = {-100, 100, 1250, 1250, -100, 100}, .np = 1};
    cobj_t entry = {.type = type, .moving = moving, .np = 1, .box = {-100, 100, 1250, 1250, -100, 100}};
    int part_index = 0, stamp = 0;
    cell_t cell = {.idx = &part_index, .n = 1};
    float moved_box[1][6] = {{-100, 1750, -100, 100, 1750, 100}};
    terrain_t terrain = {.x0 = -100, .z0 = -100, .cs = 200, .gw = 1, .gh = 1,
                         .stamp = &stamp, .nparts = 1, .co = &entry, .nco = 1, .cp = &face,
                         .ccell = &cell, .qn = &node, .qidx = &part_index,
                         .mov = &part_index, .mov_box = moved_box, .nmov = moving};
    s.world = &world;
    s.terrain = &terrain;
    const float height = moving ? 1750.0f : 1250.0f;
    const float start[3] = {0, height + (from_back ? -250.0f : 250.0f), 0};
    const float delta[3] = {0, from_back ? 500.0f : -500.0f, 0};
    int hit_part = -1;
    float t = 2;
    return shot_objects(&s, start, delta, &t, &hit_part, 1, NULL) && hit_part == 0 ? t : -1;
}

int shim_ordnance_candidate(int weapon, int owner)
{
    msim s = {0};
    const float start[3] = {0, 0, 0}, end[3] = {0, 0, 1000};
    s.player_last_shot = 99;
    s.gbl_pool[combat_weapon_kind(weapon)] = 1;
    spawn_shot_h(&s, weapon, owner, start, end, 0, -2);
    return (int)s.player_last_shot;
}

int shim_slug_chunks(int weapon, int flags, int slots, int *lifetime)
{
    msim s = {0};
    fx_defs d = {0};
    const float pos[3] = {0, 0, 0};
    d.slots[0x0b] = slots;
    s.fxd = &d;
    projectile_impact(&s, weapon, flags, pos);
    *lifetime = s.debris_count ? s.debris[0].until : 0;
    return s.debris_count;
}

void shim_ground_contact(const float origin[3], const float move[3], float h, float out[3])
{
    projectile_ground_contact(origin, move, h, out);
}

void shim_bullet_position(const float origin[3], const float move[3], float impact[3])
{
    bullet_impact_position(origin, move, impact);
}

/* A final six-tick frame with one tick left in the Arrow IV effect. */
int shim_blast_expiry(void)
{
    msim s = {0};
    mech3d world = {0};
    mech3d_part part = {.pos = {200, 0, 0}};
    struct msim_building structure = {.hp = 10};
    world.parts = &part;
    world.part_count = 1;
    s.world = &world;
    s.bld = &structure;
    s.bld_count = 1;
    s.area_count = 1;
    s.area[0] = (struct msim_area){.type = 0x23, .end = 254, .age = 253, .follow = -2};
    gbl_area_damage(&s, 6);
    return s.area_count == 0 ? structure.hp : -1;
}

int shim_headless_unit_impact(void)
{
    msim s = {0};
    fx_defs d = {0};
    fx_world fx = {0};
    mech3d_part leg = {.group = 7};
    s.fxd = &d;
    s.fxw = &fx;
    s.fx_follow = -2;
    /* A homing Arrow IV reaches a live player unit without a renderer. */
    d.slots[0x23] = 1;
    s.pl_mech_ok = 1;
    s.pl_mech.parts = &leg;
    s.pl_mech.part_count = 1;
    s.player_target = -1;
    s.now = 33;
    s.shot_count = 1;
    s.shots[0] = (msim_shot){.weapon = 34, .owner = 0, .homing = -1, .prox = 1, .life = 10};
    combat_step(&s, 0.033f);
    return s.hits == 1 && s.area_count == 1 && s.area[0].age == 6;
}

int shim_player_lock(int target, int beacon, const int32_t offset[3], float yaw, float pitch, int ticks, int *timer)
{
    msim s = {0};
    combat_unit enemy = {.narc = beacon, .y = (float)offset[1]};
    world_actor actor = {0};
    int armed = 1;
    float centre = 1250.0f;
    actor.mech.origin[0] = offset[0];
    actor.mech.origin[2] = offset[2];
    s.actor_count = 1;
    s.actors = &actor;
    s.units = &enemy;
    s.armed = &armed;
    s.centre_h = &centre;
    s.player_centre_h = centre;
    s.player_unit.narc = 1;
    s.player_unit.weapon_count = 1;  /* weapon 0 is LRM-20 */
    s.player_lock_target = target;
    s.player_aim_yaw = yaw;
    s.player_aim_pitch = pitch;
    if (*timer >= 0) { s.player_lock = 0x8040; s.player_lock_ticks = *timer; }
    player_missile_lock(&s, ticks);
    *timer = (int)s.player_lock_ticks;
    return s.player_lock;
}

int shim_ai_missile_lock(const int32_t offset[3], int32_t yaw, int32_t pitch, int frame_ticks, int32_t *timer)
{
    int flags = *timer >= 0 ? 0x8040 : 0;
    if (*timer < 0) *timer = 0;
    missile_lock_tick(&flags, timer, missile_lock_window(0, offset[0], offset[1], offset[2], yaw, pitch), frame_ticks);
    return flags;
}

float shim_projectile_axis_step(double velocity, double acceleration, int ticks, double *next_velocity)
{
    return projectile_axis_step(velocity, acceleration, ticks, next_velocity);
}

int shim_torpedo_guidance(const float *origin, const float *target, const float *velocity, float *accel, int ticks)
{
    msim_shot shot = {.x = origin[0], .y = origin[1], .z = origin[2],
                      .ax = accel[0], .ay = accel[1], .az = accel[2]};
    const int prox = torpedo_guidance(&shot, target, velocity, ticks);
    accel[0] = shot.ax;
    accel[1] = shot.ay;
    accel[2] = shot.az;
    return prox;
}

int shim_pose_eye(int unit_class, int centre_height, const int32_t *origin, float heading,
                  const int32_t *offsets, int node_count, float *eye)
{
    mech3d model = {.unit_class = unit_class, .centre_h = centre_height, .heading = heading,
                    .skel_count = node_count, .bind_count = 1, .eye_node = node_count - 1};
    memcpy(model.origin, origin, sizeof model.origin);
    for (int i = 0; i < node_count; i++) {
        model.skel_index[i] = i;
        model.skel_parent[i] = i - 1;
        memcpy(model.skel_offset[i], offsets + i * 3, sizeof model.skel_offset[i]);
    }
    mech3d_dos_hips = 1;
    mech3d_pose(&model, NULL, 0);
    mech3d_dos_hips = 0;
    return mech3d_head_point(&model, eye);
}

int shim_class2_contact(const int32_t *before, const int32_t *after, const int32_t *centre,
                        int mover_radius, int actor_radius, const int32_t *attempted,
                        const int32_t *other, int32_t *out)
{
    combat_unit unit = {.y = (float)centre[1]};
    world_actor actor = {.unit_class = 2};
    float radius = (float)actor_radius, fly_y = unit.y;
    msim sim = {.units = &unit, .actors = &actor, .actor_count = 1, .player_radius = (float)mover_radius,
                .radius = &radius, .fly_y = &fly_y};
    const float p0[3] = {(float)before[0], (float)before[1], (float)before[2]};
    const float p1[3] = {(float)after[0], (float)after[1], (float)after[2]};
    float normal[3], contact[3], velocity[3], sum;
    actor.mech.origin[0] = centre[0];
    actor.mech.origin[2] = centre[2];
    if (msim_unit_contact(&sim, -1, p0, p1, normal, contact, &sum, velocity) != 0) return 0;
    float incoming[3], other_velocity[3], projected[3];
    for (int i = 0; i < 3; i++) {
        incoming[i] = (float)attempted[i] / 65536.0f;
        other_velocity[i] = (float)other[i] / 65536.0f;
    }
    msim_contact_retest(p1, contact, sum, projected);
    const int64_t speed = (int64_t)(msim_contact_bounce_speed(incoming, other_velocity) * 65536.0f);
    for (int i = 0; i < 3; i++) {
        out[i] = (int32_t)(normal[i] * 65536.0f);
        out[i + 3] = (int32_t)projected[i];
        out[i + 6] = (int32_t)projectile_mul_round(out[i], speed);
    }
    return 1;
}

int shim_contact_retry(const int32_t *before, const int32_t *after, int scenery, int32_t *out)
{
    world_actor actors[2] = {{0}, {0}};
    combat_unit units[2] = {{0}, {.y = 25000.0f}};
    float radii[2] = {2500.0f, 15000.0f}, heights[2] = {0};
    mech3d_part part = {0};
    mech3d world = {.parts = &part, .part_count = 1};
    cobj_t entry = {.type = 6, .sph = {4437, 7500, 90977, 1000}};
    terrain_t terrain = {.co = &entry, .nco = 1};
    msim sim = {.actors = actors, .units = units, .radius = radii, .actor_count = 2,
                .centre_h = heights, .world = &world, .terrain = scenery ? &terrain : NULL,
                .player_unit = {.destroyed = 1}};
    const float start[3] = {(float)before[0], (float)before[1], (float)before[2]};
    const float end[3] = {(float)after[0], (float)after[1], (float)after[2]};
    const float other[3] = {4437, 25000, 90977};
    float projected[3];
    actors[1].mech.origin[0] = 4437;
    actors[1].mech.origin[2] = 90977;
    const int refused = actor_contact_retry(&sim, 0, start, end, other, radii[0] + radii[1], start[1], projected);
    for (int i = 0; i < 3; i++) out[i] = (int32_t)projected[i];
    return refused;
}

int shim_contact_partner(const int32_t *centres, const int32_t *after, const int32_t *velocities, int32_t *bounce)
{
    combat_unit units[2] = {{0}, {0}};
    world_actor actors[2] = {{0}, {0}};
    ai_mind minds[2] = {{0}, {0}};
    float radii[2] = {15000.0f, 15000.0f}, across[2], centre_h[2] = {0};
    msim sim = {.units = units, .actors = actors, .minds = minds, .actor_count = 2,
                .player_radius = 715.0f, .radius = radii, .across = across, .centre_h = centre_h};
    const float p1[3] = {(float)after[0], (float)after[1], (float)after[2]};
    float normal[3], contact[3], velocity[3], sum;
    for (int i = 0; i < 2; i++) {
        actors[i].mech.origin[0] = centres[3 * i];
        units[i].y = units[i].ground = (float)centres[3 * i + 1];
        actors[i].mech.origin[2] = centres[3 * i + 2];
        across[i] = (float)velocities[2 * i] * 182.0f / 65536.0f;
        minds[i].speed = (float)velocities[2 * i + 1] * 182.0f / 65536.0f;
    }
    const int hit = msim_unit_contact(&sim, -1, p1, p1, normal, contact, &sum, velocity);
    if (hit >= 0) {
        const float stopped[3] = {0};
        const int32_t speed = (int32_t)(msim_contact_bounce_speed(stopped, velocity) * 65536.0f);
        for (int i = 0; i < 3; i++)
            bounce[i] = (int32_t)projectile_mul_round((int32_t)(normal[i] * 65536.0f), speed);
    }
    return hit;
}

uint32_t shim_launch_state(int weapon, int age, int32_t *state)
{
    const float from[3] = {0, 0, 0}, to[3] = {0, 0, 10000};
    msim s = {.rng = 1};
    s.gbl_pool[combat_weapon_kind(weapon)] = 1;
    spawn_shot_h(&s, weapon, -1, from, to, (float)age, -2);
    state[0] = (int32_t)s.shots[0].age;
    state[1] = (int32_t)s.shots[0].life;
    return s.rng;
}

int shim_outer_hull(int distance, int torpedo, float *entry)
{
    mech3d_part hull = {.group = 3, .objl = 1, .sphere_ok = 1, .hull_radius = 500, .dos_sphere = {0, 0, 0, 500}};
    world_actor actor = {.unit_class = 2, .mech = {.parts = &hull, .part_count = 1}};
    combat_unit unit = {0};
    int armed = 1;
    float radius = 15000.0f;
    msim s = {.actors = &actor, .units = &unit, .actor_count = 1, .radius = &radius};
    const float start[3] = {(float)distance, 0, -1000}, step[3] = {0, 0, 2000};
    int unit_hit = -2, group = 0;
    float point[3];
    s.armed = &armed;
    hull.model.object_count = 1;
    hull.pos[0] = distance;
    *entry = 2.0f;
    shot_units(&s, -1, start, step, entry, &unit_hit, &group, torpedo ? point : NULL);
    return unit_hit == 0 ? group : 0;
}

void shim_model_sphere(const int32_t *positions, int count, int32_t *out)
{
    wtb_vertex vertices[64];
    if (count < 0 || count > 64) return;
    for (int i = 0; i < count; i++) {
        vertices[i].x = positions[3 * i];
        vertices[i].y = positions[3 * i + 1];
        vertices[i].z = positions[3 * i + 2];
    }
    const wtb_object model = {.verts = vertices, .vert_count = count};
    mech3d_dos_model_sphere(&model, out);
}

int32_t shim_projectile_sphere(const int32_t *start, const int32_t *delta,
                               const int32_t *centre, int32_t radius)
{
    int32_t direction[3];
    const int32_t length = dos_segment_direction(delta, 1, direction);
    return dos_sphere_entry(start, delta, length, centre, radius);
}

int shim_dos_probe(const int32_t *origin, const int32_t *move, const int32_t *centre, int32_t radius)
{
    mech3d_part piece = {.objl = 1, .dos_sphere = {centre[0], centre[1], centre[2], radius}};
    world_actor target = {.unit_class = 2, .mech = {.parts = &piece, .part_count = 1}};
    msim sim = {.actors = &target, .actor_count = 1};
    float start[3], end[3], ox, oz;
    int climb;
    for (int i = 0; i < 3; i++) {
        start[i] = (float)origin[i];
        end[i] = (float)(origin[i] + move[i]);
    }
    return probe_engine_ex(&sim, -1, start, end, 1, &climb, &ox, &oz) == 2;
}

uint32_t shim_ams(const int32_t *centre, const int32_t *velocity, int threshold, unsigned seed, int32_t *out)
{
    world_actor enemy = {.alliance = 1};
    msim sim = {.actors = &enemy, .actor_count = 1};
    msim_shot shot = {.weapon = 32, .owner = 0, .life = 1, .ams_d = threshold,
                      .vx = (float)velocity[0] / 65536, .vy = (float)velocity[1] / 65536,
                      .vz = (float)velocity[2] / 65536};
    const float point[3] = {(float)centre[0], (float)centre[1], (float)centre[2]};
    int32_t distance;
    const int threat = ams_threat(&sim, -1, point, &shot, &distance);
    if (threat) ams_mark_intercept(&shot, distance, threat == 2, &seed);
    out[0] = threat == 2;
    out[1] = shot.ams_d;
    out[2] = shot.prox;
    return seed;
}

void shim_projectile_launch(const float *from, const float *to, int speed, int radius, int offset, int32_t *state)
{
    msim_shot shot = {0};
    projectile_launch(&shot, from, to, speed, radius, offset);
    state[0] = (int32_t)shot.x;
    state[1] = (int32_t)shot.y;
    state[2] = (int32_t)shot.z;
    state[3] = (int32_t)(shot.vx * 65536);
    state[4] = (int32_t)(shot.vy * 65536);
    state[5] = (int32_t)(shot.vz * 65536);
}
