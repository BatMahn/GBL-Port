/* shim_msim.c - the port's msim.c with its statics reachable, for tools/audit/simdiff.py */
#include "../../src/msim.c"
float shim_leg_demand(float input, float spd, int player, float gain, int airborne, int autopilot, float prev)
{ return msim_leg_demand(input, spd, player, gain, airborne, autopilot, prev); }
float shim_servo(float cur, float tgt, float T, float ticks) { return drive_servo(cur, tgt, T, ticks); }
float shim_twist_round(float cur, float demand, float T, float ticks) { return msim_twist_round(cur, demand, T, ticks); }
/* one face against one segment (eseg_poly): v = n world vertices, nrm the face normal; returns 1 and the cut end */
int shim_seg_poly(const float *v, int n, const int32_t *nrm, const float *p0, const float *p1, float *out)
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
    if (!eseg_poly(&c, &g, nn)) return 0;
    for (a = 0; a < 3; a++) out[a] = g.e[a];
    return 1;
}

/* A projectile crosses a type 5 platform at positive elevation after it moves up 500 cm. */
float shim_shot_terrain(int moving)
{
    msim s = {0};
    mech3d_part part = {.coll = 5};
    mech3d world = {.parts = &part, .part_count = 1};
    cpoly_t face = {.n = 4, .dn = {0, 1 << 29, 0},
                    .v = {{-100, 1250, -100}, {100, 1250, -100}, {100, 1250, 100}, {-100, 1250, 100}}};
    qnode_t node = {.r = {-100, 100, 1250, 1250, -100, 100}, .np = 1};
    cobj_t entry = {.type = 5, .moving = moving, .box = {-100, 100, 1250, 1250, -100, 100}};
    int part_index = 0, stamp = 0;
    cell_t cell = {.idx = &part_index, .n = 1};
    float moved_box[1][6] = {{-100, 1750, -100, 100, 1750, 100}};
    terrain_t terrain = {.x0 = -100, .z0 = -100, .cs = 200, .gw = 1, .gh = 1,
                         .stamp = &stamp, .nparts = 1, .co = &entry, .nco = 1, .cp = &face,
                         .ccell = &cell, .qn = &node, .qidx = &part_index,
                         .mov = &part_index, .mov_box = moved_box, .nmov = moving};
    s.world = &world;
    s.terrain = &terrain;
    const float start[3] = {0, moving ? 2000 : 1500, 0}, delta[3] = {0, -500, 0};
    int hit_part = -1;
    float t = 2;
    return shot_objects(&s, start, delta, &t, &hit_part) && hit_part == 0 ? t : -1;
}
