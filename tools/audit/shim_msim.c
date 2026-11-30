/* shim_msim.c - the port's msim.c with its statics reachable, for tools/audit/simdiff.py */
#include "../../src/msim.c"
float shim_leg_demand(float input, float spd, int player, float gain, int airborne, int autopilot, float prev)
{ return msim_leg_demand(input, spd, player, gain, airborne, autopilot, prev); }
float shim_servo(float cur, float tgt, float T, float ticks) { return drive_servo(cur, tgt, T, ticks); }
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
