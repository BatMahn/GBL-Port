/* shim_msim.c - the port's msim.c with its statics reachable, for tools/audit/simdiff.py */
#include "../../src/msim.c"
float shim_leg_demand(float input, float spd, int player, float gain, int airborne, int autopilot, float prev)
{ return msim_leg_demand((int32_t)(input * 65536.0f), spd, player, gain, airborne, autopilot, prev); }
float shim_servo(float cur, float tgt, float T, float ticks) { return drive_servo(cur, tgt, T, ticks); }
float shim_angle_servo(float value, float target, int32_t interval, int32_t ticks)
{
    return msim_angle_servo(value, target, interval, ticks);
}
void shim_move_extension(const int32_t delta[3], int32_t height, int32_t radius, int32_t end[3])
{ dos_move_extension(delta, height, radius, end); }
void shim_target_geometry(int32_t x, int32_t y, int32_t z, int32_t out[4]) { msim_target_geometry(x, y, z, out); }
int shim_inspect_unit(int32_t x, int32_t z, int destroyed, unsigned char *inspected)
{
    world_actor actor = {.mech.origin = {x, 0, z}};
    combat_unit unit = {.destroyed = destroyed};
    msim sim = {.actor_count = 1, .actors = &actor, .units = &unit, .inspected = inspected};
    return msim_inspect(&sim, 0, -1);
}
void shim_collision_lods(int count, int32_t scale, const int32_t camera[3], const int32_t positions[][3],
                         const unsigned char *destroyed, const int32_t player[3], unsigned char *result)
{
    world_actor actors[24] = {0};
    combat_unit units[24] = {0};
    float heights[24];
    int armed[24];
    if (count < 0 || count > (int)(sizeof actors / sizeof actors[0])) return;
    msim s = {.actor_count = count, .actors = actors, .units = units, .centre_h = heights,
              .armed = armed, .col_repr = result, .pl_pit_ok = 1, .pl_mech_ok = 1, .player_cockpit = 1};
    for (int i = 0; i < count; i++) {
        memcpy(actors[i].mech.origin, positions[i], sizeof positions[i]);
        heights[i] = 600.0f;
        units[i].y = (float)positions[i][1] - heights[i];
        units[i].destroyed = destroyed[i];
        armed[i] = 1;
    }
    if (player) {
        memcpy(s.pl_mech.origin, player, sizeof s.pl_mech.origin);
        s.player_unit.y = (float)player[1];
    }
    const float eye[3] = {(float)camera[0], (float)camera[1], (float)camera[2]};
    msim_view_lods(&s, eye, (float)scale / 65536.0f, player != NULL);
    result[count] = (unsigned char)player_hull_repr(&s);
}

int shim_fire_sector(int32_t heading, int32_t twist, int32_t bearing) { return fire_sector_open(heading, twist, bearing); }

void shim_scenery_fire_heat(const int32_t cards[2][5], const int32_t position[3], int32_t radius,
                           int32_t ticks, int heat_enabled, int wrecked, int32_t result[2])
{
    mech3d_part parts[2] = {0};
    const mech3d world = {.parts = parts, .part_count = 2};
    world_actor actor = {0};
    combat_unit unit = {.y = (float)position[1] + 1.0f};
    int armed = 1;
    float actor_radius = (float)radius, centre_height = 0.0f;
    msim s = {.world = &world, .actor_count = 1, .actors = &actor, .units = &unit, .armed = &armed,
              .radius = &actor_radius, .centre_h = &centre_height, .player_radius = (float)radius};
    s.player[0] = (float)position[0];
    s.player[2] = (float)position[2];
    s.player_unit = (combat_unit){.y = (float)position[1], .no_heat = !heat_enabled, .destroyed = wrecked};
    actor.mech.origin[0] = position[0];
    actor.mech.origin[2] = position[2];
    for (int i = 0; i < 2; i++) {
        memcpy(parts[i].pos, cards[i], sizeof parts[i].pos);
        parts[i].dos_sphere[3] = cards[i][3];
        parts[i].objtype = cards[i][4];
    }
    scenery_fire_heat(&s, ticks);
    result[0] = (int32_t)lrintf(s.player_unit.heat_input * 65536.0f);
    result[1] = (int32_t)lrintf(unit.heat_input * 65536.0f);
}

void shim_wreck_move(int32_t y, const int32_t speed[3], int32_t ticks, int collision, int32_t result[7])
{
    world_actor actor = {.mech.origin = {935, 0, 1200}};
    combat_unit unit = {.y = 70.0f + (float)y};
    unsigned char scattered[2] = {0};
    msim sim = {.actor_count = collision, .actors = &actor, .units = &unit,
                .scattered = scattered, .player_radius = 50.0f, .player_centre_h = 620.0f};
    mech3d mech = {.origin = {1000, y, 1200}};
    sim.player_unit = (combat_unit){.destroyed = 1, .y = (float)y, .vy = (float)speed[1] / 65536.0f};
    float velocity[2] = {(float)speed[0] * (182.0f / 65536.0f), (float)speed[2] * (182.0f / 65536.0f)};
    combat_set_planet(&(combat_planet){.gravity_g = 1});
    msim_wreck_move(&sim, -1, &mech, velocity, ticks);
    result[0] = mech.origin[0];
    result[1] = (int32_t)sim.player_unit.y + 620;
    result[2] = mech.origin[2];
    result[3] = (int32_t)lrintf(sim.player_unit.vy * 65536.0f);
    result[4] = msim_wreck_scattered(&sim, -1);
    result[5] = (int32_t)lrintf(velocity[0] * (65536.0f / 182.0f));
    result[6] = (int32_t)lrintf(velocity[1] * (65536.0f / 182.0f));
}

void shim_flight_wreck(int32_t altitude, int32_t floor, const int32_t speed[3],
                       int32_t ticks, int airborne, int32_t result[8])
{
    unsigned char scattered[2] = {0};
    const float y = (float)altitude;
    float flight_y = y;
    combat_unit unit = {.destroyed = 1, .y = y, .ground = y, .vy = (float)speed[1] / 65536.0f};
    ai_mind mind = {.flight_airborne = airborne};
    world_actor actor = {.mech.origin = {1000, altitude, 1200}};
    int index = 0, stamp = 0;
    cell_t cell = {.idx = &index, .n = 1};
    cobj_t ground = {.type = 0, .root = -1, .box = {-5000, 5000, (float)floor - 5000, (float)floor, -5000, 5000}};
    terrain_t terrain = {.co = &ground, .nco = 1, .x0 = -5000, .z0 = -5000, .cs = 10000,
                         .gw = 1, .gh = 1, .ccell = &cell, .stamp = &stamp, .nparts = 1};
    msim sim = {.actor_count = 1, .actors = &actor, .units = &unit, .minds = &mind, .fly_y = &flight_y,
                .scattered = scattered, .terrain = &terrain, .player_unit.destroyed = 1};
    float velocity[2] = {(float)speed[0] * (182.0f / 65536.0f), (float)speed[2] * (182.0f / 65536.0f)};
    combat_set_planet(&(combat_planet){.gravity_g = 1});
    msim_wreck_move(&sim, 0, &actor.mech, velocity, ticks);
    memcpy(result, actor.mech.origin, sizeof actor.mech.origin);
    result[3] = (int32_t)lrintf(unit.vy * 65536.0f);
    result[4] = msim_wreck_scattered(&sim, 0);
    result[5] = (int32_t)lrintf(velocity[0] * (65536.0f / 182.0f));
    result[6] = (int32_t)lrintf(velocity[1] * (65536.0f / 182.0f));
    result[7] = mind.flight_airborne;
}

static void record_wreck_effect(void *data, int type, const float pos[3], int sound)
{
    (void)sound;
    int32_t *result = data;
    int32_t *entry = result + 1 + 4 * result[0]++;
    entry[0] = type;
    for (int axis = 0; axis < 3; axis++) entry[axis + 1] = (int32_t)pos[axis];
}

void shim_wreck_effects(const int32_t *ticks, int count, int turret, int32_t result[][10])
{
    world_actor actor = {.unit_class = 3, .mech.origin = {1000, 0, 1200}};
    combat_unit unit = {.destroyed = 1, .y = 888.0f};
    int32_t deadlines[2] = {0};
    int armed = 1;
    float centre = 312.0f;
    msim s = {.actor_count = turret, .actors = &actor, .units = &unit, .armed = &armed, .centre_h = &centre,
              .player = {1000.0f, 0.0f, 1200.0f}, .player_centre_h = centre,
              .wreck_until = deadlines, .on_effect = record_wreck_effect};
    if (!turret) s.player_unit = unit;
    for (int i = 0; i < count; i++) {
        s.now = (int32_t)(((int64_t)ticks[i] * 1000 + 181) / 182);
        s.shot_user = result[i];
        s.debris_count = 0;
        s.area_count = 0;
        wrecks(&s);
        const int32_t *last = result[i] + 1 + 4 * (result[i][0] ? result[i][0] - 1 : 0);
        if (s.debris_count > 0 && last[0] != 3)
            record_wreck_effect(result[i], 0x10b, s.debris[0].p, 0);
        result[i][9] = deadlines[0];
    }
}

int32_t shim_debris_damage(const int32_t position[3], const int32_t blast[3], int32_t part_radius,
                           int32_t blast_radius, int32_t hp, int32_t damage, int direct)
{
    msim sim = {.debris_count = 1, .debris = {{
        .kind = 2, .hp = hp, .sphere = {0, 0, 0, part_radius}}}};
    const float centre[3] = {(float)blast[0], (float)blast[1], (float)blast[2]};
    for (int axis = 0; axis < 3; axis++) sim.debris[0].p[axis] = (float)position[axis];
    if (direct) debris_damage(&sim, 0, damage);
    else debris_area_damage(&sim, centre, blast_radius, damage);
    return sim.debris_count ? sim.debris[0].hp : -1;
}

void shim_debris_launch(int32_t gravity, int count, int32_t result[][6])
{
    msim s = {.planet.gravity_g = (float)gravity / 1940.0f};
    for (int i = 0; i < count; i++) {
        msim_debris d = {0};
        launch_debris(&s, &d, 1820);
        for (int axis = 0; axis < 3; axis++) {
            result[i][axis] = (int32_t)lrintf(d.v[axis] * 65536.0f);
            result[i][axis + 3] = (int32_t)lrintf(d.spin[axis] * 65536.0f);
        }
    }
}

void shim_debris_motion(int32_t y, int32_t radius, const int32_t movement[6], int32_t ticks, int32_t gravity,
                        uint32_t seed, int32_t result[16])
{
    msim s = {.planet.gravity_g = (float)gravity / 1940.0f, .dos_rng = seed, .debris_count = 1,
              .debris = {{.kind = 2, .p = {0, (float)y, 0}, .sphere = {0, 0, 0, radius},
                          .rotation = {0, 0, 1 << 29, 0, 1 << 29, 0, -(1 << 29), 0, 0},
                          .until = 1820, .moving = 1}}};
    msim_debris *d = &s.debris[0];
    for (int axis = 0; axis < 3; axis++) {
        d->v[axis] = (float)movement[axis] / 65536.0f;
        d->spin[axis] = (float)movement[axis + 3] / 65536.0f;
    }
    debris_step(&s, ticks);
    for (int axis = 0; axis < 3; axis++) {
        result[axis] = (int32_t)d->p[axis] - (axis == 1 ? y : 0);
        result[axis + 12] = (int32_t)lrintf(d->v[axis] * 65536.0f);
    }
    memcpy(result + 3, d->rotation, sizeof d->rotation);
    result[15] = d->moving;
}

void shim_chunk_lifetime(int32_t result[10])
{
    fx_defs defs = {0};
    defs.slots[0x0b] = 1;
    msim s = {.now = 1000, .fxd = &defs, .debris_count = 1, .debris = {{
        .kind = 0, .part = 0, .p = {0, 2, 0}, .v = {0, -1, 0}, .moving = 1, .motion_slot = 5,
        .until = 182, .rotation = {0, 0, 1 << 29, 0, 1 << 29, 0, -(1 << 29), 0, 0}
    }}};
    msim_debris *chunk = &s.debris[0];
    effect_step(&s, 10);
    debris_step(&s, 10);
    result[0] = chunk->until != 0;
    result[1] = s.debris_count == 1 && chunk->moving;
    result[2] = s.dos_rng_index;
    result[3] = (int32_t)lrintf(chunk->v[1] * 65536.0f);

    const float impact[3] = {10, 20, 30};
    spawn_debris(&s, 1, impact);
    result[4] = s.debris_count;
    result[5] = chunk->motion_slot;
    result[6] = chunk->rotation[2];
    for (int axis = 0; axis < 3; axis++) result[7 + axis] = (int32_t)chunk->p[axis];
}

void shim_detached_lifetime(int32_t now, int ending, int32_t result[4])
{
    msim sim = {.now = (now * 1000 + 181) / 182, .ending = ending, .debris_count = 1,
                .debris = {{.kind = 2, .p = {0, 2, 0}, .v = {1, -1, 0}, .moving = 1,
                            .until = 3640, .rotation = {1 << 29, 0, 0, 0, 1 << 29, 0, 0, 0, 1 << 29}}}};
    debris_step(&sim, 10);
    result[0] = sim.debris_count;
    result[1] = sim.debris_count && sim.debris[0].moving;
    result[2] = (int32_t)sim.dos_rng_index;
    result[3] = (int32_t)sim.debris[0].p[0];
}

int shim_debris_contact(const int32_t start[3], const int32_t delta[3],
                        const int32_t centre[3], int32_t radius, int32_t out[3])
{
    msim sim = {.debris_count = 1, .debris = {{
        .kind = 2, .sphere = {0, 0, 0, radius}}}};
    float origin[3], move[3], contact[3], nearest = INFINITY;
    for (int axis = 0; axis < 3; axis++) {
        origin[axis] = (float)start[axis];
        move[axis] = (float)delta[axis];
        sim.debris[0].p[axis] = (float)centre[axis];
    }
    const int hit = shot_debris(&sim, origin, move, &nearest, contact) >= 0;
    if (hit)
        for (int axis = 0; axis < 3; axis++) out[axis] = (int32_t)contact[axis];
    return hit;
}

void shim_debris_projectile(int32_t hit_points, int32_t out[3])
{
    msim sim = {.debris_count = 1, .debris = {{
        .kind = 2, .hp = hit_points, .p = {0, 100, 100}, .sphere = {0, 0, 0, 60}}}, .shot_count = 1,
        .shots = {{.y = 100, .vz = 200, .weapon = 11, .owner = -1, .homing = -2, .life = 20}}};
    projectile_step(&sim, 1);
    out[0] = sim.shot_count;
    out[1] = sim.debris_count && sim.debris[0].kind == 2 ? sim.debris[0].hp : -1;
    out[2] = sim.hits;
}

void shim_cheat_blast(const int32_t origin[3], int32_t pool_radius, const int32_t *ticks, int count, int32_t *out)
{
    world_actor target = {0};
    combat_unit unit = {0};
    msim sim = {.actors = &target, .actor_count = 1, .units = &unit};
    fx_defs fx = {0};
    int armed = 1;
    float centre_height = 0.0f;
    sim.armed = &armed;
    sim.player[0] = 10000000.0f;
    sim.centre_h = &centre_height;
    sim.fxd = &fx;
    if (pool_radius > 0) {
        fx.slots[0x16] = 1;
        fx.radius[0x16][0] = (float)pool_radius;
    }
    target.mech.origin[0] = origin[0];
    target.mech.origin[2] = origin[2];
    unit.y = (float)origin[1];
    for (int loc = 0; loc < MEK_LOC_COUNT; loc++) unit.armor[loc] = 1024.0f;
    const int damage_live = combat_damage_live;
    combat_damage_live = 1;
    msim_cheat_blast(&sim, 0);
    for (int i = 0; i < 3; i++) out[i] = (int32_t)sim.cheat_blast.centre[i];
    out[3] = sim.cheat_blast.limit;
    for (int i = 0; i < count; i++) {
        cheat_blast_step(&sim, ticks[i]);
        out[4 + 3 * i] = sim.cheat_blast.radius;
        out[5 + 3 * i] = sim.cheat_blast.ticks_left;
        out[6 + 3 * i] = (int32_t)lrintf((1024.0f - unit.armor[0]) * 65536.0f);
    }
    combat_damage_live = damage_live;
}

void shim_aim_point(int32_t yaw, int32_t pitch, const int32_t eye[3], int32_t range, int32_t out[6])
{
    const float origin[3] = {(float)eye[0], (float)eye[1], (float)eye[2]};
    float direction[3], target[3];
    aim_direction((float)yaw / 65536.0f, (float)pitch / 65536.0f, direction);
    aim_point(origin, direction, range, target);
    for (int i = 0; i < 3; i++) {
        out[i] = (int32_t)(direction[i] * 65536.0f);
        out[i + 3] = (int32_t)target[i];
    }
}

int32_t shim_aim_sphere(const int32_t origin[3], const int32_t vector[3], const int32_t sphere[4],
                       int player, int destroyed, int32_t *reticle)
{
    mech3d_part piece = {.objl = 1, .group = 3,
                         .pos = {(float)sphere[0], (float)sphere[1], (float)sphere[2]},
                         .dos_sphere = {0, 0, 0, sphere[3]}};
    world_actor actor = {.mech = {.parts = &piece, .part_count = 1}};
    combat_unit unit = {.destroyed = destroyed};
    int armed = 1;
    msim sim = {.actors = &actor, .actor_count = 1, .units = &unit, .armed = &armed, .reticle_actor = 1};
    const float start[3] = {(float)origin[0], (float)origin[1], (float)origin[2]};
    const float direction[3] = {(float)vector[0] / 65536.0f, (float)vector[1] / 65536.0f,
                                (float)vector[2] / 65536.0f};
    float length;
    const int hit = aim_ray(&sim, player ? -1 : 1, start, direction, &length);
    *reticle = sim.reticle_actor;
    return hit ? (int32_t)length : -1;
}

void shim_flight_drive(int32_t heading, int32_t speed, int32_t input, int ticks, int grounded,
                       const int32_t velocity[2], int32_t out[5])
{
    out[0] = velocity[0];
    out[1] = velocity[1];
    msim_dos_horizontal_motion(heading, speed, ticks, grounded, 0, out, out + 2);
    out[4] = ground_leg_demand(input, speed, 0);
}

int shim_reciprocal_flight_contact(int partner, const int32_t attempted_velocity[3], int32_t velocity[3])
{
    world_actor actors[2] = {{.unit_class = 2}, {.unit_class = 2}};
    combat_unit units[2] = {{.y = 15000}, {.y = 25000}};
    ai_mind minds[2] = {{.flight_contact = partner}, {0}};
    float height[2] = {15000, 25000}, radii[2] = {5000, 5000};
    msim sim = {.actors = actors, .units = units, .minds = minds, .actor_count = 2,
                .fly_y = height, .radius = radii, .player_unit = {.destroyed = 1}};
    const float point[3] = {0, 25000, 0};
    float centre[3], normal[3], radius, other[3];
    for (int axis = 0; axis < 3; axis++) minds[0].flight_attempt[axis] = (float)attempted_velocity[axis] / 65536.0f;
    const int hit = msim_unit_contact(&sim, 1, point, normal, centre, &radius, other);
    if (hit >= 0) for (int axis = 0; axis < 3; axis++) velocity[axis] = (int32_t)(other[axis] * 65536.0f);
    return hit;
}

int shim_fire_line_unit(int pilot_level, int blocker_z)
{
    mech3d_part target_part = {.objl = 1, .pos = {0, 0, 20000}, .dos_sphere = {0, 0, 0, 200}};
    mech3d_part blocker_part = {.objl = 1, .pos = {0, 0, blocker_z}, .dos_sphere = {0, 0, 0, 200}};
    world_actor actors[3] = {{.ai_level = pilot_level}, {0}, {0}};
    combat_unit units[3] = {{0}};
    float heights[3] = {0};
    msim sim = {.actor_count = 3, .actors = actors, .units = units, .centre_h = heights};
    actors[1].mech.parts = &target_part;
    actors[1].mech.part_count = 1;
    actors[2].mech.parts = &blocker_part;
    actors[2].mech.part_count = 1;
    const float target[3] = {0, 0, 20000};
    return !fire_line_blocked(&sim, 0, 1, -1, target);
}

int shim_fire_line_debris(int32_t z, int32_t out[2])
{
    world_actor actors[1] = {{.ai_level = 4}};
    combat_unit units[1] = {{0}};
    float heights[1] = {0};
    msim sim = {.actor_count = 1, .actors = actors, .units = units, .centre_h = heights,
                .debris_count = 1, .debris = {{.kind = 2, .sphere = {0, 0, 0, 200}}}};
    const float origin[3] = {0.0f, 0.0f, 0.0f}, target[3] = {0.0f, 0.0f, 20000.0f};
    float x, y;
    int climb;
    sim.debris[0].p[2] = (float)z;
    out[0] = probe_engine_ex(&sim, 0, origin, target, 1, &climb, &x, &y);
    out[1] = climb;
    return !fire_line_blocked(&sim, 0, 1, -1, target);
}

int shim_jump_target_probe(int self_y, int target_y, int self_centre, int target_centre, int blockers)
{
    world_actor actors[2] = {{0}, {.mech.origin = {0, 0, 20000}}};
    combat_unit units[2] = {{.y = (float)self_y}, {.y = (float)target_y}};
    float centres[2] = {(float)self_centre, (float)target_centre};
    msim sim = {.actor_count = 2, .actors = actors, .units = units, .centre_h = centres};
    ai_view view = {.enemy_z = 20000};
    const float own_y = msim_unit_centre_y(&sim, 0), enemy_y = msim_unit_centre_y(&sim, 1);
    for (int i = 0; i < 2; i++) {
        if (!(blockers & (1 << i))) continue;
        sim.debris[sim.debris_count++] = (msim_debris){
            .kind = 2, .p = {0, i ? enemy_y : (own_y + enemy_y) * 0.5f, 10000},
            .sphere = {0, 0, 0, 80},
        };
    }
    jump_target_probe(&sim, 0, 1, &view);
    return view.los_blocked_low | (view.jump_reachable << 1);
}

int shim_fire_line_player(int destroyed, int intact, int scattered, int32_t cockpit_x, int32_t wreck_x)
{
    mech3d_part cockpit = {.objl = 1, .pos = {(float)cockpit_x, 0, 10000}, .dos_sphere = {0, 0, 0, 200}};
    mech3d_part wreck = cockpit;
    wreck.pos[0] = (float)wreck_x;
    world_actor actors[2] = {{.ai_level = 4}, {0}};
    combat_unit units[2] = {{0}};
    unsigned char gone[3] = {0, 0, (unsigned char)scattered};
    float heights[2] = {0};
    msim sim = {.actor_count = 2, .actors = actors, .units = units, .centre_h = heights, .scattered = gone,
                .player_unit = {.destroyed = destroyed, .intact_out = intact},
                .player_cockpit = 1, .pl_mech_ok = 1, .pl_pit_ok = 1, .pl_wreck_ok = 1,
                .pl_pit = {.parts = &cockpit, .part_count = 1}, .pl_wreck = {.parts = &wreck, .part_count = 1}};
    const float target[3] = {0, 0, 20000};
    return !fire_line_blocked(&sim, 0, 1, -1, target);
}
int shim_startup_ready_at(int32_t now, unsigned delay) { return (int)startup_ready_at(now, delay); }
void shim_boot_rolls(const unsigned *limits, unsigned *rolls, int count)
{
    msim sim = {0};
    for (int i = 0; i < count; i++) rolls[i] = dos_roll(&sim, limits[i]);
}

int shim_masc_check(int tick, int checked, int offline, int invulnerable, int heat, unsigned seed, int32_t *state)
{
    msim sim = {.masc_checked_at = checked, .dos_rng = seed,
                .player_unit = {.invulnerable = invulnerable, .heat = (float)heat / 65536.0f,
                                .heat_mark = (float)heat / 65536.0f}};
    const int malfunction = masc_check(&sim, &sim.player_unit, tick, offline);
    state[0] = sim.masc_checked_at;
    state[1] = (int32_t)sim.dos_rng_index;
    state[2] = (int32_t)(sim.player_unit.heat * 65536.0f);
    return malfunction;
}
int shim_sighting(int x, int z, int destroyed, int range, int groupmate)
{
    world_actor actors[3] = {{.alliance = 1, .mech.origin = {-22261, 151478, 8736}},
                             {.friendly = 1, .unit_class = 3, .mech.origin = {x, 146200, z}},
                             {.alliance = 1}};
    combat_unit units[3] = {[1] = {.destroyed = destroyed}};
    ai_mind minds[3] = {[2] = {.state = AI_TARGET, .tgt = 1}};
    int armed[3] = {1, 1, groupmate != 0};
    int down[3] = {0, 0, groupmate == 2};
    msim sim = {.actors = actors, .actor_count = 3, .units = units, .armed = armed,
                .minds = minds, .powered_down = down, .player = {-26045, 0, 4900}};
    float distance;
    int target = c7_pick(&sim, 0, &distance);
    return target != -2 && distance < (float)range ? target + 1 : -1;
}
int shim_ordered_target(int order, int target, int destroyed)
{
    world_actor actors[3] = {{.friendly = 1}, {.alliance = 1}, {.alliance = 1}};
    combat_unit units[3] = {[2] = {.destroyed = destroyed}};
    int armed[3] = {1, 1, 1};
    int orders[3] = {order}, targets[3] = {target};
    ai_mind minds[3] = {{.state = AI_ATTACK, .target = 1, .tgt = order < 0 ? target : 1}};
    msim sim = {.actors = actors, .actor_count = 3, .units = units, .armed = armed,
                .minds = minds, .cmd = orders, .cmd_target = targets};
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
    struct msim_building building = {.hp = hp, .mn = {1100, 200, 6900}, .mx = {1800, 600, 7600}};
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

int shim_objective_range(int table, int kind, const int32_t from[3], const int32_t to[3],
                         int radius, int shown, int online)
{
    const float height = 675;
    world_actor actors[2] = {{.table = 1, .leader = 1}, {.table = 2, .leader = 1}};
    combat_unit units[2] = {{.y = from[1] - height}, {.y = to[1] - 550}};
    float centres[2] = {height, 550};
    int armed[2] = {1, 1};
    msim_nav nav = {.x = to[0], .y = to[1], .z = to[2], .radius = radius, .shown = shown};
    wtb_vertex verts[2] = {{.x = 20, .y = -8, .z = -50}, {.x = 70, .y = 14, .z = 20}};
    wtb_object object = {.verts = verts, .vert_count = 2};
    mech3d_part part = {.pos = {to[0] - 45, to[1] - 3, to[2] + 15},
                        .model = {.objects = &object, .object_count = 1}};
    mech3d world = {.parts = &part, .part_count = 1};
    struct msim_building building = {.hp = 100};
    msim sim = {.actors = actors, .actor_count = 2, .units = units, .centre_h = centres, .armed = armed,
                .player = {from[0], 0, from[2]}, .player_unit = {.y = from[1] - height},
                .player_centre_h = height, .player_online_at = online ? 0 : 1000,
                .nav_count = 1, .world = &world, .bld = &building, .bld_count = 1};
    sim.navs[0] = nav;
    actors[0].mech.origin[0] = from[0];
    actors[0].mech.origin[2] = from[2];
    actors[1].mech.origin[0] = to[0];
    actors[1].mech.origin[2] = to[2];
    const int within = tgt_within(&sim, table, kind, kind == 2 ? 1 : 0);
    return within | (sim.navs[0].visited << 1);
}

unsigned shim_volley_warning_roll(int level, int weapon, int target, int started, unsigned seed)
{
    world_actor actors[2] = {{.ai_level = level, .alliance = 1}, {.alliance = 0}};
    ai_mind minds[2] = {{.tgt = target}, {.state = AI_ATTACK, .man = 0}};
    combat_unit units[2] = {{.weapon_count = 1, .weapons = {{.weapon = weapon}}}};
    int armed[2] = {1, 1};
    msim sim = {.actors = actors, .actor_count = 2, .minds = minds, .ai_ok = 1,
                .units = units, .armed = armed, .dos_rng = seed};
    ai_volley_warnings(&sim, 0, started ? 1 : 0);
    return sim.dos_rng;
}

unsigned shim_group_volley_warning(int selection, unsigned seed, int *maneuver)
{
    world_actor actors[2] = {{.ai_level = 2, .alliance = 1}, {.ai_level = 3, .alliance = 0}};
    ai_mind minds[2] = {{.tgt = 1}, {.state = AI_ATTACK, .man = 0, .forced_man = -1}};
    combat_unit units[2] = {{.weapon_count = 3, .group_fire = 1, .ai_sel = selection, .ai_trigger = 1,
        .weapons = {{.weapon = 0, .state = CW_READY}, {.weapon = 22, .state = CW_READY}, {.weapon = 21, .state = CW_READY}}},
        {.jets = 1, .jet_fuel = 100}};
    int armed[2] = {1, 1};
    msim sim = {.actors = actors, .actor_count = 2, .minds = minds, .ai_ok = 1,
                .units = units, .armed = armed, .dos_rng = seed};
    ai_volley_warnings(&sim, 0, combat_ai_trigger(&units[0]));
    *maneuver = minds[1].forced_man < 0 ? minds[1].man : minds[1].forced_man;
    return sim.dos_rng;
}

int shim_avoid_deadline(int now_ms, int reverse, int immobile, int32_t *deadline, int *side, int32_t controls[2])
{
    world_actor actor = {.unit_class = 2, .speed = 525.0f};
    combat_unit unit = {.immobile = immobile};
    ai_mind mind = {.throttle = 0.5f, .turn = 60.0f, .reverse = reverse};
    int32_t length = 1499;
    msim sim = {.actors = &actor, .units = &unit, .actor_count = 1, .now = now_ms,
                .avoid_next = deadline, .avoid_side = side, .avoid_len = &length};
    const int active = avoid_obstacles(&sim, 0, &mind, 0, (float)controls[0] / 65536.0f, (float)controls[1] / 1024.0f);
    controls[0] = (int32_t)lrintf(mind.turn * 65536.0f);
    controls[1] = (int32_t)lrintf(mind.throttle * 1024.0f);
    return active;
}
int shim_avoid_turn_side(int32_t dx, int32_t dz, int32_t heading) { return avoid_turn_side(dx, dz, heading); }

int32_t shim_avoid_length(int32_t vx, int32_t vz, int mech) { return avoid_probe_length(vx, vz, mech); }

void shim_avoid_probe(const int32_t position[3], int32_t heading, int32_t length, int side, int step, int radius, int32_t state[6])
{
    const float origin[3] = {(float)position[0], (float)position[1], (float)position[2]};
    float start[3], end[3];
    avoid_probe_points(origin, heading, length, side, step, radius ? radius - 1 : 0, start, end);
    for (int axis = 0; axis < 3; axis++) {
        state[axis] = (int32_t)start[axis];
        state[3 + axis] = (int32_t)end[axis];
    }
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
        c.v[j][a] = (int32_t)lrintf(v[j * 3 + a]);
        if (c.v[j][a] < c.mn[a]) c.mn[a] = c.v[j][a];
        if (c.v[j][a] > c.mx[a]) c.mx[a] = c.v[j][a];
    }
    eseg_set(&g, p0, p1);
    g.projectile_step = projectile_step;
    if (!eseg_poly(&c, &g, nn)) return 0;
    for (a = 0; a < 3; a++) out[a] = g.e[a];
    return 1;
}

int shim_ground_polygon(const int32_t *v, const int32_t *normal, int x, int z)
{
    cpoly_t face = {.n = 4};
    for (int i = 0; i < 4; i++)
        for (int axis = 0; axis < 3; axis++) face.v[i][axis] = v[i * 3 + axis];
    memcpy(face.dn, normal, sizeof face.dn);
    qnode_t node = {.r = {-200000, 200000, -200000, 200000, -200000, 200000}, .np = 1};
    int index = 0;
    const terrain_t terrain = {.qn = &node, .cp = &face, .qidx = &index};
    const float *discarded;
    float height = 0.0f;
    qt_ground(&terrain, 0, x, z, &height, &discarded);
    return (int)height;
}

/* A projectile crosses a type 5 platform at positive elevation after it moves up 500 cm. */
float shim_shot_terrain(int moving, int type, int from_back, int projectile)
{
    msim s = {0};
    mech3d_part part = {.coll = type};
    mech3d world = {.parts = &part, .part_count = 1};
    cpoly_t face = {.n = 4, .dn = {0, 1 << 29, 0},
                    .v = {{-100, 1250, -100}, {100, 1250, -100}, {100, 1250, 100}, {-100, 1250, 100}}};
    qnode_t node = {.r = {-100, 100, 1250, 1250, -100, 100}, .np = 1};
    cobj_t entry = {.type = type, .moving = moving, .np = 1, .box = {-100, 100, 1250, 1250, -100, 100},
                    .sph = {0, 1250, 0, 500}, .lsph = {0, 1750, 0, 500}};
    if (moving) {
        for (int i = 0; i < face.n; i++) face.v[i][1] += 500;
        if (moving == 1) node.r[3] += 500;
    }
    int part_index = 0, stamp = 0;
    cell_t cell = {.idx = &part_index, .n = 1};
    float moved_box[1][6] = {{-100, 1750, -100, 100, 1750, 100}};
    terrain_t terrain = {.x0 = -100, .z0 = -100, .cs = 200, .gw = 1, .gh = 1,
                         .stamp = &stamp, .nparts = 1, .co = &entry, .nco = 1, .cp = &face,
                         .ccell = &cell, .qn = &node, .qidx = &part_index,
                         .mov = &part_index, .mov_box = moved_box, .nmov = moving != 0};
    s.world = &world;
    s.terrain = &terrain;
    const float height = moving ? 1750.0f : 1250.0f;
    const float span = moving == 3 ? 750.0f : 250.0f;
    const float start[3] = {0, height + (from_back ? -span : span), 0};
    const float delta[3] = {0, from_back ? 2 * span : -2 * span, 0};
    if (!projectile) {
        float end[3] = {0, start[1] + delta[1], 0}, box[6], sphere[4], normal[3];
        eseg_t g;
        eseg_set(&g, start, end);
        return cobj_now(&s, &entry, box, sphere) &&
               cobj_seg(&s, &entry, box, sphere, 0.0f, &g, normal) ? g.len / (2 * span) : -1;
    }
    int hit_part = -1;
    float t = 2;
    return shot_objects(&s, start, delta, &t, &hit_part, 1, NULL, NULL) && hit_part == 0 ? t : -1;
}

int32_t shim_scenery_lod(const int32_t height[2], const int32_t size[2], int32_t depth,
                          int32_t scale, int moving, int rebuild, int32_t x, int view, int fine_last)
{
    wtb_vertex vertices[2][4] = {0};
    wtb_poly polygons[2] = {{.n = 4, .idx = {0, 1, 2, 3}}, {.n = 4, .idx = {0, 1, 2, 3}}};
    wtb_object objects[2] = {
        {.vert_count = 4, .poly_count = 1, .verts = vertices[0], .polys = &polygons[0], .dos_lod = 1000},
        {.vert_count = 4, .poly_count = 1, .verts = vertices[1], .polys = &polygons[1], .dos_lod = 1}
    };
    for (int model = 0; model < 2; model++) {
        for (int v = 0; v < 4; v++) {
            vertices[model][v].x = v == 0 || v == 3 ? -size[model] : size[model];
            vertices[model][v].y = height[model];
            vertices[model][v].z = v < 2 ? -size[model] : size[model];
        }
    }
    if (!fine_last) {
        const wtb_object first = objects[0];
        objects[0] = objects[1];
        objects[1] = first;
    }
    mech3d_part part = {.coll = 7, .moving = moving, .model = {.objects = objects, .object_count = 2}};
    const mech3d world = {.parts = &part, .part_count = 1};
    msim s = {0};
    msim_set_world(&s, &world);
    const int first = wtb_dos_lod_first(&part.model);
    if (view == 1) {
        const float eye[3] = {0, (float)height[1], (float)-depth};
        const int64_t rows[3][3] = {{1 << 29, 0, 0}, {0, 1 << 29, 0}, {0, 0, 1 << 29}};
        const int32_t focal[2] = {65536, 65536};
        msim_dos_scenery_view(&s, eye, rows, focal, 1, 10000, scale);
    } else if (view == 0) {
        msim_dos_scenery_lod(&s, 0, wtb_dos_lod_at(&part.model, first, depth, scale));
    }
    if (rebuild) msim_set_world(&s, &world);
    const terrain_t *terrain = s.terrain;
    const float start[3] = {(float)x, 2500, 0}, end[3] = {(float)x, 250, 0};
    float normal[3];
    eseg_t segment;
    eseg_set(&segment, start, end);
    const int hit = terrain && terrain->nco && cobj_seg(&s, &terrain->co[0], NULL, NULL, 0, &segment, normal);
    msim_free(&s);
    return hit ? (int32_t)lrintf(segment.e[1]) : -1;
}

int32_t shim_scenery_convergence(int obstacle, int32_t screen_z, int32_t target_z, int32_t radius)
{
    wtb_vertex vertices[2][4] = {
        {{.x = -200, .y = 200}, {.x = -200, .y = 1000}, {.x = 200, .y = 1000}, {.x = 200, .y = 200}},
        {{.x = -300, .y = 300, .z = -300}, {.x = 300, .y = 900, .z = 300}}
    };
    wtb_poly poly = {.n = 4, .idx = {0, 1, 2, 3}};
    wtb_object objects[2] = {
        {.vert_count = 4, .poly_count = 1, .verts = vertices[0], .polys = &poly, .dos_lod = -1},
        {.vert_count = 2, .verts = vertices[1], .dos_lod = -1}
    };
    mech3d_part parts[2] = {
        {.coll = obstacle == 1 ? 1 : 4, .pos = {0, 0, screen_z}, .model = {.objects = objects, .object_count = 1}},
        {.coll = 6, .pos = {0, 0, target_z}, .dos_sphere = {0, 600, 0, radius},
         .model = {.objects = objects + 1, .object_count = 1}}
    };
    const mech3d world = {.parts = parts, .part_count = 2};
    msim s = {0};
    msim_set_world(&s, &world);
    struct msim_building target = {.intact = 1, .hp = 1};
    s.bld = &target;
    s.bld_count = 1;
    terrain_t *terrain = s.terrain;
    terrain->thing_of[1] = 0;
    if (obstacle == 2) {
        s.debris_count = 1;
        s.debris[0] = (msim_debris){.kind = 2, .p = {0, 600, (float)screen_z}, .sphere = {0, 0, 0, 447}};
    }
    const float eye[3] = {0, 600, 0}, direction[3] = {0, 0, 1};
    float distance;
    const int found = aim_ray(&s, -1, eye, direction, &distance);
    s.bld = NULL;
    msim_free(&s);
    return found ? (int32_t)lrintf(distance) : -1;
}

int shim_projectile_scenery(const int32_t start[3], const int32_t delta[3],
                           const int32_t objects[4][11], int count, int mode, int32_t contact[3], const int32_t aim_direction16[3])
{
    cobj_t entries[4] = {0};
    mech3d_part parts[4] = {0};
    int index[] = {0, 1, 2, 3}, stamps[4] = {0};
    cell_t cell = {.idx = index, .n = count};
    mech3d world = {.parts = parts, .part_count = count};
    terrain_t terrain = {.co = entries, .nco = count, .ccell = &cell, .nparts = count, .stamp = stamps,
                         .x0 = -100000, .z0 = -100000, .cs = 200000, .gw = 1, .gh = 1};
    msim scene = {.world = &world, .terrain = &terrain};
    for (int i = 0; i < count; i++) {
        entries[i].part = i;
        entries[i].type = parts[i].coll = objects[i][0];
        entries[i].root = -1;
        for (int k = 0; k < 6; k++) entries[i].box[k] = (float)objects[i][k + 1];
        for (int k = 0; k < 4; k++) entries[i].sph[k] = (float)objects[i][k + 7];
    }
    float from[3], move[3], point[3], best = INFINITY;
    for (int axis = 0; axis < 3; axis++) {
        from[axis] = (float)start[axis];
        move[axis] = (float)delta[axis];
    }
    int part;
    if (!shot_objects(&scene, from, move, &best, &part, mode, aim_direction16, point)) return -1;
    for (int axis = 0; axis < 3; axis++) contact[axis] = (int32_t)lrintf(point[axis]);
    return part;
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

int shim_structure_damage(int hp, int type, int damage, int *effect_type)
{
    mech3d_part part = {.parent_obj = -1};
    mech3d world = {.parts = &part, .part_count = 1};
    struct msim_building structure = {.hp = hp, .type = type, .destroyed = -1};
    msim sim = {.world = &world, .bld = &structure, .bld_count = 1};
    msim_damage_building(&sim, 0, (float)damage);
    *effect_type = sim.area_count ? sim.area[0].type : -1;
    return structure.hp;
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
    s.area[0] = (struct msim_area){.type = 0x23, .duration = 254, .age = 253, .follow = -2};
    gbl_area_damage(&s, 6);
    return s.area_count == 0 ? structure.hp : -1;
}

static void record_blast_order(void *user, const char *message)
{
    int *order = user;
    int building;
    if (sscanf(message, "%*fs %d", &building) == 1) order[++order[0]] = building;
}

void shim_blast_order(const int pool_order[3], int result[4])
{
    static const int types[3] = {3, 4, 12};
    fx_defs defs = {0};
    fx_world effects = {0};
    mech3d_part parts[3] = {0};
    mech3d world = {.parts = parts, .part_count = 3};
    struct msim_building buildings[3] = {0};
    msim sim = {.world = &world, .bld = buildings, .bld_count = 3,
                .fxd = &defs, .fxw = &effects, .fx_follow = -2,
                .log = record_blast_order, .log_user = result};
    result[0] = 0;
    for (int i = 0; i < 3; i++) {
        parts[i].pos[0] = i * 2000;
        parts[i].parent_obj = -1;
        buildings[i].intact = i;
        buildings[i].destroyed = -1;
        buildings[i].type = 0xb0;
        buildings[i].hp = 1;
        snprintf(buildings[i].name, sizeof buildings[i].name, "%d", i);
        defs.slots[types[i]] = 1;
        defs.radius[types[i]][0] = 50;
        defs.pool_order[types[i]][0] = pool_order[i] + 1;
        const float position[3] = {(float)parts[i].pos[0], 0, 0};
        effect(&sim, types[i], position, 0);
    }
    gbl_area_damage(&sim, 6);
}

void shim_blast_chain(int initial_slot, int chain_slot, int32_t result[3])
{
    fx_defs defs = {0};
    fx_world pool = {0};
    mech3d_part parts[2] = {{.parent_obj = -1}, {.parent_obj = -1, .pos = {600, 0, 0}}};
    mech3d world = {.parts = parts, .part_count = 2};
    struct msim_building buildings[2] = {{.hp = 1, .intact = 0, .destroyed = -1, .type = 0xb0},
                                         {.hp = 1, .intact = 1, .destroyed = -1, .type = 0xb0}};
    msim sim = {.world = &world, .bld = buildings, .bld_count = 2, .fxd = &defs, .fxw = &pool,
                .fx_follow = -2, .fx_frame_ticks = 6, .now = 550};
    defs.slots[3] = defs.slots[0x0d] = 1;
    defs.radius[3][0] = 50;
    defs.radius[0x0d][0] = 1000;
    defs.pool_order[3][0] = initial_slot + 1;
    defs.pool_order[0x0d][0] = chain_slot + 1;
    effect(&sim, 3, (const float[]){0, 0, 0}, 0);
    gbl_area_damage(&sim, 6);
    result[0] = buildings[0].hp + buildings[1].hp;
    result[1] = pool.e[chain_slot].end - sim_ticks(&sim);
    sim.now += 33;
    gbl_area_damage(&sim, 6);
    result[2] = buildings[0].hp + buildings[1].hp;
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
    s.fx_frame_ticks = 6;
    s.shot_count = 1;
    s.shots[0] = (msim_shot){.weapon = 34, .owner = 0, .homing = -1, .prox = 1, .life = 10};
    combat_step(&s, s.now);
    return s.hits == 1 && fx.e[0].alive && fx.e[0].type == 0x23 && fx.e[0].end - sim_ticks(&s) == fx_duration(0x23);
}

int shim_effect_lifetime(int ticks, int after_pass)
{
    fx_defs defs = {0};
    fx_world world = {0};
    msim s = {.now = 1000, .fxw = &world, .fxd = &defs, .fx_frame_ticks = ticks, .fx_follow = -2};
    const float position[3] = {0};
    defs.slots[0xe] = 1;
    if (after_pass) effect_step(&s, ticks);
    const int index = fx_start(&s, 0xe, position);
    if (!after_pass) effect_step(&s, ticks);
    return index < 0 || !world.e[index].alive ? -1 : world.e[index].end - sim_ticks(&s);
}

int shim_effect_expiry_order(void)
{
    fx_defs defs = {0};
    fx_world world = {0};
    msim s = {.now = 1000, .fxw = &world, .fxd = &defs, .fx_frame_ticks = 6, .fx_follow = -2};
    const float position[3] = {0};
    defs.slots[0xe] = 1;
    fx_spawn(&world, &defs, 0xe, position, sim_ticks(&s) - fx_duration(0xe));
    projectile_impact(&s, 25, FX_HIT_UNIT | FX_HIT_PLAYER, position);
    const int refused = s.fx_refused;
    effect_step(&s, 6);
    return refused && fx_start(&s, 0xe, position) == 0;
}

int shim_effect_sound(int type, unsigned seed)
{
    msim sim = {.dos_rng = seed};
    return effect_sound(&sim, type);
}

int shim_jet_sound(int player, int fuel, int ticks) { return jet_sound(player, fuel, ticks); }

static void capture_jet_sound(void *user, int sound, const float position[3])
{
    int32_t *state = user;
    state[0] = sound;
    state[1] = position ? (int32_t)position[1] : INT32_MIN;
}

void shim_idle_jet_sound(int32_t state[2])
{
    world_actor actor = {.unit_class = 1, .friendly = 1,
                         .mech = {.part_count = 1, .mount_local_ok = 1u << 7, .mount_local = {[7] = {0, 400, 0}}}};
    combat_unit unit = {.y = 1000, .jet_on = 1, .jet_fuel = 449};
    float height = 1000.0f;
    int armed = 1;
    msim sim = {.actors = &actor, .units = &unit, .armed = &armed, .actor_count = 1, .height = &height,
                .player_unit = {.destroyed = 1}, .shot_user = state, .on_sound = capture_jet_sound};
    combat_actor_step(&sim, 0, 60, 11);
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

int shim_ai_selected_missile_lock(int weapon, int skill, uint32_t *rng)
{
    msim sim = {.dos_rng = *rng};
    const int locked = ai_selected_missile_lock(&sim, weapon, skill);
    *rng = sim.dos_rng;
    return locked;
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

int shim_projectile_rear(int32_t heading, int32_t vx, int32_t vz)
{
    const float angle = projectile_incidence((float)heading / 65536.0f, (double)vx / 65536.0, (double)vz / 65536.0);
    return angle > -90.0f && angle < 90.0f;
}

void shim_shot_frame(int weapon, int ticks, const int32_t position[3],
                     const int32_t velocity[3], int32_t end[3])
{
    msim sim = {.shot_count = 1};
    msim_shot *shot = &sim.shots[0];
    *shot = (msim_shot){.x = position[0], .y = position[1], .z = position[2],
                        .vx = velocity[0] / 65536.0, .vy = velocity[1] / 65536.0,
                        .vz = velocity[2] / 65536.0, .weapon = weapon,
                        .owner = -1, .homing = -2, .life = 1000};
    projectile_step(&sim, ticks);
    end[0] = (int32_t)shot->x;
    end[1] = (int32_t)shot->y;
    end[2] = (int32_t)shot->z;
}

void shim_projectile_pool_order(int slots[5])
{
    msim sim = {0};
    const float start[3] = {0, 1000, 0}, target[3] = {0, 1000, 1000};
    sim.gbl_pool[0] = 2;
    sim.pool_slot[0][0] = 32;
    sim.pool_slot[0][1] = 33;
    sim.gbl_pool[9] = 1;
    sim.pool_slot[9][0] = 191;
    spawn_shot_h(&sim, 32, 0, start, target, 0, -2);
    msim_shot *first_laser = spawn_shot_h(&sim, 22, 0, start, target, 0, -2);
    first_laser->life = 1;
    spawn_shot_h(&sim, 22, 0, start, target, 0, -2);
    for (int i = 0; i < 3; i++) slots[i] = sim.shots[i].pool_slot;
    projectile_step(&sim, 1);
    slots[3] = sim.shots[0].pool_slot;
    slots[4] = sim.shots[1].pool_slot;
}

void shim_full_projectile_pool(int32_t state[4])
{
    world_actor friendly = {.alliance = 0};
    msim sim = {.actor_count = 1, .actors = &friendly};
    const float from[3] = {0, 1000, 0}, to[3] = {0, 1000, 1000};
    state[0] = spawn_shot_h(&sim, 22, -1, from, to, 0, -2) != NULL;
    state[1] = spawn_shot_h(&sim, 22, 0, from, to, 0, -2) != NULL;
    state[2] = sim.career[0x13];
    state[3] = sim.career[0x2a];
}

int shim_missile_guidance(const float *origin, const float *target, const float *velocity, float *accel, int ticks, int torpedo)
{
    msim_shot shot = {.x = origin[0], .y = origin[1], .z = origin[2],
                      .ax = accel[0], .ay = accel[1], .az = accel[2]};
    const double course[3] = {velocity[0], velocity[1], velocity[2]};
    const int prox = missile_guidance(&shot, target, course, ticks, torpedo);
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

int shim_pose_weapon_mount(const int32_t angles[4], const int32_t origin[3],
                           const int32_t offsets[12], float mount[3], float rotation[9])
{
    mech3d model = {.centre_h = 900, .skel_count = 5, .bind_count = 1,
                    .twist_node = 2, .pitch_node = 3, .eye_node = -1,
                    .heading = angles[0] / 65536.0f, .tilt = angles[1] / 65536.0f,
                    .twist = angles[2] / 65536.0f, .gun_pitch = angles[3] / 65536.0f};
    memcpy(model.origin, origin, sizeof model.origin);
    memcpy(model.skel_offset[0], offsets, sizeof model.skel_offset[0]);
    for (int i = 0; i < model.skel_count; i++) {
        model.skel_index[i] = i;
        model.skel_parent[i] = i - 1;
        if (i > 1) memcpy(model.skel_offset[i], offsets + (i - 1) * 3, sizeof model.skel_offset[i]);
    }
    for (int i = 0; i < 8; i++) model.pofo_node[i] = -1;
    model.pofo_node[0] = 4;
    const int saved_hips = mech3d_dos_hips;
    mech3d_dos_hips = 1;
    mech3d_pose(&model, NULL, 0);
    mech3d_dos_hips = saved_hips;
    const float root[3] = {(float)origin[0], (float)origin[1], (float)origin[2]};
    mech3d_mount_rot(&model, 0, model.heading, rotation);
    return mech3d_mount_world(&model, 0, root, model.heading, mount);
}

int shim_dos_anim_track(const uint8_t *data, size_t bytes, int rate, const int32_t (*frames)[4],
                        int count, int32_t (*result)[7])
{
    anim_set set;
    anim_player player;
    if (anim_parse(data, bytes, &set) != 0) return -1;
    anim_player_init(&player, rate);
    for (int i = 0; i < count; i++) {
        if (frames[i][3]) anim_player_hold(&player);
        anim_player_step_dos(&set, &player, frames[i][1], frames[i][2], rate, frames[i][0]);
        result[i][0] = player.on;
        result[i][1] = player.key;
        result[i][2] = player.cur;
        result[i][3] = (int32_t)player.left;
        result[i][4] = player.dur;
        result[i][5] = player.dos_pending[0];
        result[i][6] = player.dos_value[0];
    }
    return 0;
}

void shim_dos_anim_rotation(const int32_t (*frames)[3], int count, int32_t (*result)[10])
{
    const mech3d model = {.bind_count = 2, .bind_node = {7, 7}, .bind_track = {0, 1},
                          .twist_node = -1, .pitch_node = -1};
    const anim_set set = {.track_count = 2, .tracks = {{.type = 3}, {.type = 4}}};
    anim_player player;
    anim_player_init(&player, 37);
    player.dos_rot_left[0] = 128;
    player.dos_rot[0][0] = player.dos_rot[0][4] = player.dos_rot[0][8] = 1 << 29;
    for (int i = 0; i < count; i++) {
        player.dos_applied = frames[i][0];
        player.dos_step[0] = frames[i][1];
        player.dos_step[1] = frames[i][2];
        mech3d_dos_anim_apply(&model, &set, &player);
        memcpy(result[i], player.dos_rot[0], sizeof player.dos_rot[0]);
        result[i][9] = (int32_t)player.dos_rot_left[0];
    }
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
    if (msim_unit_contact(&sim, -1, p1, normal, contact, &sum, velocity) != 0) return 0;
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

int shim_contact_retry(const int32_t *before, const int32_t *after, int scenery, int player, int32_t *out)
{
    world_actor actors[2] = {{0}, {0}};
    combat_unit units[2] = {{0}, {.y = 25000.0f}};
    float radii[2] = {2500.0f, 15000.0f}, heights[2] = {0};
    mech3d_part part = {.dos_sphere = {4437, 7500, 90977, 1000}};
    mech3d world = {.parts = &part, .part_count = 1};
    cobj_t entry = {.type = 6, .sph = {4437, 7500, 90977, 1000}};
    int stamp = 0;
    terrain_t terrain = {.co = &entry, .nco = 1, .nparts = 1, .stamp = &stamp};
    msim sim = {.actors = actors, .units = units, .radius = radii, .actor_count = 2,
                .centre_h = heights, .world = &world, .terrain = scenery ? &terrain : NULL,
                .player_unit = {.destroyed = !player}, .player_radius = 2500.0f};
    units[0].destroyed = player;
    const float start[3] = {(float)before[0], (float)before[1], (float)before[2]};
    const float end[3] = {(float)after[0], (float)after[1], (float)after[2]};
    const float other[3] = {4437, 25000, 90977};
    float projected[3];
    actors[1].mech.origin[0] = 4437;
    actors[1].mech.origin[2] = 90977;
    const int refused = msim_unit_contact_retry(&sim, player ? -1 : 0, start, end, other,
                                                  radii[0] + radii[1], player ? 721.0f : start[1], projected);
    for (int i = 0; i < 3; i++) out[i] = (int32_t)projected[i];
    return refused;
}

int shim_contact_partner(const int32_t *centres, const int32_t *after, const int32_t *velocities,
                         int32_t player_radius, int32_t other_radius, int32_t state[6])
{
    combat_unit units[2] = {{0}, {0}};
    world_actor actors[2] = {{0}, {0}};
    ai_mind minds[2] = {{0}, {0}};
    float radii[2] = {(float)other_radius, (float)other_radius}, across[2], centre_h[2] = {0};
    msim sim = {.units = units, .actors = actors, .minds = minds, .actor_count = 2,
                .player_radius = (float)player_radius, .radius = radii, .across = across, .centre_h = centre_h};
    const float p1[3] = {(float)after[0], (float)after[1], (float)after[2]};
    float normal[3], contact[3], velocity[3], sum;
    for (int i = 0; i < 2; i++) {
        actors[i].mech.origin[0] = centres[3 * i];
        units[i].y = units[i].ground = (float)centres[3 * i + 1];
        actors[i].mech.origin[2] = centres[3 * i + 2];
        across[i] = (float)velocities[2 * i] * 182.0f / 65536.0f;
        minds[i].speed = (float)velocities[2 * i + 1] * 182.0f / 65536.0f;
    }
    const int hit = msim_unit_contact(&sim, -1, p1, normal, contact, &sum, velocity);
    if (hit >= 0) {
        const float stopped[3] = {0};
        const int32_t speed = (int32_t)(msim_contact_bounce_speed(stopped, velocity) * 65536.0f);
        float projected[3];
        msim_contact_retest(p1, contact, sum, projected);
        for (int i = 0; i < 3; i++) {
            state[i] = (int32_t)projectile_mul_round((int32_t)(normal[i] * 65536.0f), speed);
            state[i + 3] = (int32_t)projected[i];
        }
    }
    return hit;
}

uint32_t shim_launch_state(int weapon, int age, int32_t *state)
{
    const float from[3] = {0, 0, 0}, to[3] = {0, 0, 10000};
    msim s = {.dos_rng = 1};
    s.gbl_pool[combat_weapon_kind(weapon)] = 1;
    spawn_shot_h(&s, weapon, -1, from, to, (float)age, -2);
    state[0] = (int32_t)s.shots[0].age;
    state[1] = (int32_t)s.shots[0].life;
    return s.dos_rng;
}

int shim_damage_rolls(int cursor, int location, int32_t armor, int32_t damage, int32_t state[16])
{
    msim s = {0};
    combat_unit unit = {.roll = dos_roll, .context = &s};
    for (int i = 0; i < cursor; i++) (void)dos_roll(&s, 1);
    for (int i = 0; i < 8; i++) {
        unit.armor[i] = (float)armor / 65536.0f;
        unit.internal[i] = 30.0f;
    }
    combat_damage_at(&unit, (float)damage / 65536.0f, location, &s.rng);
    for (int i = 0; i < 8; i++) {
        state[2 * i] = (int32_t)lrintf(unit.armor[i] * 65536.0f);
        state[2 * i + 1] = (int32_t)lrintf(unit.internal[i] * 65536.0f);
    }
    return (int)s.dos_rng_index;
}

int32_t shim_arm_pitch(int32_t yaw, int32_t pitch, const int32_t eye[3], const int32_t pivot[3], int32_t range)
{
    mech3d mech = {.eye_ok = 1, .gun_pivot_ok = 1};
    for (int i = 0; i < 3; i++) {
        mech.eye_pos[i] = (float)eye[i];
        mech.gun_pivot[i] = (float)pivot[i];
    }
    mech.eye_rot[2] = (float)dos_sin(yaw) / (1 << 29);
    mech.eye_rot[8] = (float)dos_cos(yaw) / (1 << 29);
    return (int32_t)lrintf(msim_arm_pitch(&mech, (float)pitch / 65536.0f, range) * 65536.0f);
}

void shim_player_eye_aim(const int32_t angles[5], int32_t aim[4])
{
    mech3d model = {.centre_h = 900, .skel_count = 4, .bind_count = 1,
                    .skel_index = {0, 1, 2, 3}, .skel_parent = {-1, 0, 1, 2}, .bind_node = {1},
                    .twist_node = 2, .pitch_node = -1, .eye_node = 3,
                    .heading = angles[0] / 65536.0f, .tilt = angles[2] / 65536.0f,
                    .twist = angles[3] / 65536.0f};
    const anim_set set = {.track_count = 1, .key_count = 1,
                          .tracks = {{.type = 3, .pose = {0, angles[1] / 65536.0f}}}};
    const int saved_hips = mech3d_dos_hips;
    mech3d_dos_hips = 1;
    mech3d_pose(&model, &set, 1.0f);
    mech3d_dos_hips = saved_hips;
    float direction[3];
    const float yaw = msim_eye_yaw(&model);
    aim_direction(yaw, angles[4] / 65536.0f, direction);
    aim[0] = (int32_t)lrintf(yaw * 65536.0f);
    for (int i = 0; i < 3; i++) aim[1 + i] = (int32_t)(direction[i] * 65536.0f);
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
    shot_units(&s, -1, start, step, entry, &unit_hit, &group, NULL, torpedo ? point : NULL);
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

int shim_scenery_sphere_contact(const int32_t destination[3], int32_t mover_radius,
                               const int32_t sphere[4], int32_t result[6])
{
    mech3d_part part = {.dos_sphere = {sphere[0], sphere[1], sphere[2], sphere[3]}};
    mech3d world = {.parts = &part, .part_count = 1};
    cobj_t object = {.type = 6};
    terrain_t terrain = {.co = &object, .nco = 1};
    msim scene = {.world = &world, .terrain = &terrain};
    const float end[3] = {(float)destination[0], (float)destination[1], (float)destination[2]};
    float projected[3], normal[3];
    int hit;
    if (!sphere_push(&scene, end, (float)mover_radius, projected, normal, &hit)) return 0;
    for (int axis = 0; axis < 3; axis++) {
        result[axis] = (int32_t)projected[axis];
        result[axis + 3] = (int32_t)(normal[axis] * 65536.0f);
    }
    return 1;
}

void shim_camera_jolt(const int32_t direction[3], const int32_t *steps, int count, int32_t *result)
{
    msim_camera_jolt jolt = {0};
    int32_t now = 1000;
    msim_camera_jolt_start(&jolt, direction, now);
    for (int i = 0; i < count; i++) {
        if (i != 0) now += steps[i];
        result[5 * i] = msim_camera_jolt_step(&jolt, now, steps[i], result + 5 * i + 1);
    }
}

int shim_objective_reach(const int32_t from[3], const int32_t to[3], int32_t radius,
                         int online, int shown, int *visited)
{
    msim scene = {.now = 100, .player_online_at = online ? 100.0f : 200.0f};
    scene.player[0] = (float)from[0];
    scene.player_unit.y = (float)from[1];
    scene.player[2] = (float)from[2];
    scene.navs[0] = (msim_nav){.shown = shown, .x = (float)to[0], .y = (float)to[1],
                               .z = (float)to[2], .radius = (float)radius};
    const int result = tgt_within(&scene, 0, 1, 0);
    *visited = scene.navs[0].visited;
    return result;
}

int shim_ai_nav_approach(int32_t radius, int32_t distance)
{
    msim scene = {.nav_count = 1};
    scene.navs[0].radius = (float)radius;
    ai_library library = {0};
    ai_mind mind = {.state = AI_GODIRECT, .man = -1};
    ai_view view = {.has_goal = 1, .goal_dist = (float)distance};
    float position[3];
    if (!task_pos(&scene, 0x10000, position, &view.goal_radius)) return -1;
    ai_step(&library, &mind, &view, 1, 1);
    return (int)(mind.throttle * 1024.0f);
}

void shim_ai_nav_geometry(int32_t x, int32_t z, int32_t heading, int32_t result[3])
{
    ai_library library = {0};
    ai_mind mind = {.state = AI_GODIRECT, .man = -1};
    ai_view view = {.has_goal = 1, .goal_radius = 10000.0f, .heading = (float)heading / 65536.0f};
    nav_geometry(&view, (float)x, (float)z, &view.goal_dist, &view.goal_bearing);
    ai_step(&library, &mind, &view, 1, 1);
    result[0] = (int32_t)view.goal_dist;
    result[1] = (int32_t)(mind.turn * 65536.0f);
    result[2] = (int32_t)(mind.throttle * 1024.0f);
}

int shim_scenery_box_segment(const int32_t start[3], const int32_t delta[3],
                             const int32_t bounds[6], int32_t result[7])
{
    msim scene = {0};
    cobj_t object = {.type = 1};
    float from[3], to[3], box[6], normal[3];
    eseg_t segment;
    for (int axis = 0; axis < 3; axis++) {
        from[axis] = (float)start[axis];
        to[axis] = (float)(start[axis] + delta[axis]);
    }
    for (int i = 0; i < 6; i++) box[i] = (float)bounds[i];
    eseg_set(&segment, from, to);
    segment.walk_length = dos_segment_direction(delta, 0, segment.walk_dir);
    if (!cobj_seg(&scene, &object, box, NULL, 0.0f, &segment, normal)) return 0;
    result[0] = segment.walk_length;
    for (int axis = 0; axis < 3; axis++) {
        result[1 + axis] = (int32_t)segment.e[axis];
        result[4 + axis] = (int32_t)(normal[axis] * 65536.0f);
    }
    return 1;
}

int shim_scenery_box_impact(const int32_t start[3], const int32_t delta[3],
                            const int32_t velocity[3], int32_t result[6])
{
    cobj_t object = {.type = 1, .sph = {0, 0, 0, 3465},
                     .box = {-2000, 2000, -2000, 2000, -2000, 2000}};
    int stamp = 0, index = 0;
    cell_t cell = {.idx = &index, .n = 1};
    terrain_t terrain = {.co = &object, .nco = 1, .ccell = &cell, .nparts = 1,
                         .stamp = &stamp, .x0 = -4000, .z0 = -4000, .cs = 8000, .gw = 1, .gh = 1};
    mech3d_part part = {0};
    mech3d world = {.parts = &part, .part_count = 1};
    msim scene = {.world = &world, .terrain = &terrain};
    float x = (float)(start[0] + delta[0]), z = (float)(start[2] + delta[2]), dy = (float)delta[1];
    float speed = (float)velocity[2] * (182.0f / 65536.0f);
    float across = (float)velocity[0] * (182.0f / 65536.0f), vy = (float)velocity[1] / 65536.0f;
    const float y = (float)start[1] - 675.0f;
    const int hit = !msim_can_move(&scene, (float)start[0], (float)start[2], x, z, y, dy, 675, 600);
    if (hit)
        msim_world_impact3(&scene, (float)start[0], (float)start[2], &x, &z, y, &dy,
                           675, 600, 0, &speed, &across, &vy);
    result[0] = (int32_t)lrintf(x);
    result[1] = start[1] + (int32_t)lrintf(dy);
    result[2] = (int32_t)lrintf(z);
    result[3] = (int32_t)lrintf(across * (65536.0f / 182.0f));
    result[4] = (int32_t)lrintf(vy * 65536.0f);
    result[5] = (int32_t)lrintf(speed * (65536.0f / 182.0f));
    return hit;
}

void shim_scenery_wall_contact(const int32_t start[2], const int32_t move[2],
                              const int32_t velocity[2], int32_t result[4])
{
    /* The MAROSCN1 face crossed in the directional jet replay. */
    enum { wall_z = -29568 };
    cpoly_t face = {.n = 4, .nrm = {0, 0, -1}, .dn = {0, 0, -65709 * 8192},
                    .v = {{30000, -1000, wall_z}, {45000, -1000, wall_z},
                          {45000, 2000, wall_z}, {30000, 2000, wall_z}}};
    cobj_t object = {.type = 7, .np = 1, .sph = {37500, 500, wall_z, 8000}};
    int stamp = 0, index = 0;
    cell_t cell = {.idx = &index, .n = 1};
    terrain_t terrain = {.co = &object, .nco = 1, .cp = &face, .ccell = &cell, .nparts = 1,
                         .stamp = &stamp, .x0 = 30000, .z0 = -40000, .cs = 20000, .gw = 1, .gh = 1};
    mech3d_part part = {0};
    mech3d world = {.parts = &part, .part_count = 1};
    msim scene = {.world = &world, .terrain = &terrain};
    float x = (float)(start[0] + move[0]), z = (float)(start[1] + move[1]), dy = 0, vy = 0;
    float speed = (float)velocity[1] * (182.0f / 65536.0f), across = (float)velocity[0] * (182.0f / 65536.0f);
    msim_world_impact3(&scene, (float)start[0], (float)start[1], &x, &z, 0, &dy, 675, 600, 0, &speed, &across, &vy);
    result[0] = (int32_t)lrintf(x);
    result[1] = (int32_t)lrintf(z);
    result[2] = (int32_t)lrintf(across * (65536.0f / 182.0f));
    result[3] = (int32_t)lrintf(speed * (65536.0f / 182.0f));
}

int32_t shim_projectile_sphere(const int32_t *start, const int32_t *delta,
                               const int32_t *centre, int32_t radius)
{
    int32_t direction[3];
    const int32_t length = dos_segment_direction(delta, 1, direction);
    return dos_sphere_entry(start, delta, length, centre, radius);
}

int shim_projectile_unit_contact(const int32_t start[3], const int32_t delta[3],
                                 const int32_t centre[3], int32_t radius, int32_t point[3])
{
    mech3d_part piece = {.group = 3, .objl = 1, .dos_sphere = {0, 0, 0, radius}};
    world_actor actor = {.unit_class = 2, .mech = {.parts = &piece, .part_count = 1}};
    combat_unit target = {0};
    int armed = 1, unit, group;
    float envelope = 10000.0f, first = INFINITY;
    msim sim = {.actors = &actor, .actor_count = 1, .units = &target, .armed = &armed, .radius = &envelope};
    float from[3], move[3], impact[3];
    for (int axis = 0; axis < 3; axis++) {
        from[axis] = (float)start[axis];
        move[axis] = (float)delta[axis];
        piece.pos[axis] = (float)centre[axis];
        actor.mech.origin[axis] = centre[axis];
    }
    unit = -2;
    group = 0;
    shot_units(&sim, -1, from, move, &first, &unit, &group, NULL, impact);
    if (unit != 0) return 0;
    for (int axis = 0; axis < 3; axis++) point[axis] = (int32_t)lrintf(impact[axis]);
    return group;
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

int shim_dos_obstacle(const int32_t origin[3], const int32_t move[3], const int32_t centre[3],
                      int32_t radius, int cockpit_class)
{
    const float sphere[4] = {(float)centre[0], (float)centre[1], (float)centre[2], (float)radius};
    mech3d_part piece = {.objl = 1, .dos_class = (uint8_t)cockpit_class, .dos_sphere = {centre[0], centre[1], centre[2], radius}};
    mech3d world = {.parts = &piece, .part_count = 1};
    cobj_t object = {.type = 6};
    memcpy(object.sph, sphere, sizeof sphere);
    int stamp = 0;
    terrain_t terrain = {.co = &object, .nco = 1, .nparts = 1, .stamp = &stamp};
    msim sim = {0};
    if (cockpit_class) {
        sim.pl_mech_ok = sim.pl_pit_ok = sim.player_cockpit = 1;
        sim.pl_pit = world;
    } else {
        sim.world = &world;
        sim.terrain = &terrain;
    }
    float start[3], end[3], ox, oz;
    int climb;
    for (int axis = 0; axis < 3; axis++) {
        start[axis] = (float)origin[axis];
        end[axis] = (float)(origin[axis] + move[axis]);
    }
    int hit = probe_engine_ex(&sim, 0, start, end, 1, &climb, &ox, &oz);
    return (hit != 0) | (climb << 1);
}

int shim_finish_ai_volley(int has_round, int32_t *state)
{
    const int weapon = 21;
    const int kind = combat_weapon_kind(weapon);
    world_actor actor = {.unit_class = 3, .friendly = 1, .mech = {.heading = 90.0f}};
    combat_unit unit = {.weapon_count = 1, .no_heat = 1};
    ai_mind mind = {.state = AI_TARGET, .tgt = -2};
    int armed = 1;
    float height = 1000.0f, radius = 1000.0f;
    msim sim = {.actors = &actor, .actor_count = 1, .armed = &armed, .units = &unit, .height = &height, .radius = &radius,
                .ai_ok = 1, .minds = &mind, .boot_frame = 4, .player_target = -1, .player_unit = {.destroyed = 1}};
    sim.gbl_pool[kind] = 1;
    unit.weapons[0] = (combat_weapon){.weapon = weapon, .state = CW_FIRING, .shots = has_round, .ammo = -1,
                                      .t = (float)sim_weapons[weapon].interval - 1.0f, .homing = -2};
    msim_step(&sim, 6);
    const int launched = sim.shot_count;
    state[0] = unit.weapons[0].pulses_due;
    state[1] = unit.weapons[0].shots;
    state[2] = launched ? (int32_t)sim.shots[0].vx : 0;
    state[3] = launched ? (int32_t)sim.shots[0].age : -1;
    msim_step(&sim, 6);
    state[4] = sim.shot_count ? (int32_t)sim.shots[0].age : -1;
    return launched;
}

uint32_t shim_ams(const int32_t *centre, const int32_t *velocity, int threshold, unsigned seed, int class_, int32_t *out)
{
    world_actor actors[2] = {{.alliance = 1}, {.unit_class = class_}};
    combat_unit units[2] = {0};
    float centre_h[2] = {0, class_ == 3 ? 0.0f : 1200.0f};
    float fly_y[2] = {NAN, class_ == 2 ? (float)centre[1] : NAN};
    msim sim = {.actors = actors, .actor_count = 2, .units = units, .centre_h = centre_h,
                .fly_y = fly_y, .player_centre_h = 550.0f, .dos_rng = seed};
    msim_shot shot = {.weapon = 32, .owner = 0, .life = 1, .ams_d = threshold,
                      .vx = (float)velocity[0] / 65536, .vy = (float)velocity[1] / 65536,
                      .vz = (float)velocity[2] / 65536};
    actors[1].mech.origin[0] = centre[0];
    actors[1].mech.origin[2] = centre[2];
    units[1].y = centre[1] - (class_ == 2 ? 0.0f : centre_h[1]);
    sim.player[0] = (float)centre[0];
    sim.player[2] = (float)centre[2];
    sim.player_unit.y = centre[1] - sim.player_centre_h;
    const int defender = class_ ? 1 : -1;
    float point[3];
    unit_centre(&sim, defender, point);
    int32_t distance;
    const int threat = ams_threat(&sim, defender, point, &shot, &distance);
    if (threat) ams_mark_intercept(&sim, &shot, distance, threat == 2);
    out[0] = threat == 2;
    out[1] = shot.ams_d;
    out[2] = shot.prox;
    return sim.dos_rng;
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
