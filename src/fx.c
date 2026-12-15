/*
 * fx.c - weapon effects (see fx.h).
 */
#include "fx.h"
#include "bwd.h"
#include "wtb.h"
#include "wtable.h"   /* the weapon table's muzzle effects */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* GBL MW2.EXE 0xb0d04 (36 x 0x2c): { +0 duration ticks, +8 sound, +0x10 light }, as GBL has them (its durations,
 * e.g. 273 / 254 / 582); GBL's changes over the base rows: 10 "burning" (was empty: 910 ticks, sound 467, lit), 22 the nuke 1820 ticks (5460),
 * 32 / 33 the Torpedo's 36-tick flashes, 34 the torpedo blast (254, sound 457), 35 Arrow IV (254, sound 465) */
static const int TABLE[FX_TYPES][3] = {   /* duration, sound, light */
    {273, 251, 0}, {273, 251, 0}, {273, 251, 0}, {254, 210, 1}, {254, 210, 1}, {91, 250, 0},
    {582, 235, 1}, {400, 188, 0}, {91, 248, 0}, {163, 239, 0}, {910, 467, 1}, {1820, -1, 0},
    {400, 210, 1}, {582, 246, 1}, {72, 249, 0}, {72, 249, 0}, {72, 249, 0}, {109, 255, 1},
    {145, 252, 0}, {364, 210, 1}, {364, 210, 1}, {582, 235, 1}, {1820, 209, 1}, {36, -1, 0},
    {36, -1, 0}, {72, -1, 0}, {36, -1, 0}, {36, -1, 0}, {36, -1, 0}, {36, -1, 0},
    {36, -1, 0}, {36, -1, 0}, {36, -1, 0}, {36, -1, 0}, {254, 457, 1}, {254, 465, 1},
};

int fx_muzzle(int weapon, int k)
{
    const sim_weapon_gx *x = sim_wx(weapon);   /* GBL: its table's +0x18 / +0x1c */
    return x ? (k == 0 ? x->fx0 : k == 1 ? x->fx1 : -1) : -1;
}

/* GBL MW2.EXE 0xb0d04's new fields {damaging +0x18, damage +0x20, heat +0x24, flags +0x28} */
static const int TABLE_GBL_X[FX_TYPES][4] = {   /* damaging, damage/tick 16.16, heat/tick 16.16, flags */
    {0,256,0,0}, {0,256,0,0}, {0,256,0,0}, {1,256,0,0}, {1,256,0,0}, {0,256,0,0}, {1,256,0,0}, {1,256,0,0},
    {0,256,0,0}, {0,256,0,0}, {1,128,1024,3}, {0,256,0,0}, {1,256,0,0}, {1,256,0,0}, {0,256,0,0}, {0,256,0,0},
    {0,256,0,0}, {1,256,0,0}, {0,256,0,0}, {1,256,0,0}, {1,256,0,0}, {1,256,0,0}, {1,8192,1024,2}, {0,256,0,0},
    {0,256,0,0}, {0,256,0,0}, {0,256,0,0}, {0,256,0,0}, {0,256,0,0}, {0,256,0,0}, {0,256,0,0}, {0,256,0,0},
    {0,256,0,0}, {0,256,0,0}, {1,1024,0,0}, {1,8192,0,2},
};
int fx_duration(int type) { return type >= 0 && type < FX_TYPES ? TABLE[type][0] : 0; }
int fx_sound(int type) { return type >= 0 && type < FX_TYPES ? TABLE[type][1] : -1; }
int fx_light(int type) { return type >= 0 && type < FX_TYPES ? TABLE[type][2] : 0; }
int fx_damaging(int type) { return type >= 0 && type < FX_TYPES ? TABLE_GBL_X[type][0] : 0; }
int fx_damage16(int type) { return type >= 0 && type < FX_TYPES ? TABLE_GBL_X[type][1] : 256; }
int fx_heat16(int type) { return type >= 0 && type < FX_TYPES ? TABLE_GBL_X[type][2] : 0; }
int fx_flags(int type) { return type >= 0 && type < FX_TYPES ? TABLE_GBL_X[type][3] : 0; }

static int rd16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

int fx_impact_type(int visual, int flags)
{
    int t = visual & 0xFF;
    if (visual < 0 || t >= 0x24) return -1;   /* GBL 0x52040: types up to 0x23 */
    if (t == 0x22 || t == 0x23) {   /* GBL 0x52040: the Torpedo / Arrow IV take the missiles' mapping
                                                       * (0x52125): their own blast only on a unit */
        if (flags & FX_HIT_GROUND) t = 0x0c;
        else if (flags & FX_HIT_PLAYER) t = 0x11;
        else if (flags & FX_HIT_STRUCT) t = 0x13;
        return t;
    }
    switch (t) {
    case 0: case 1: case 2:   /* lasers */
        if (flags & FX_HIT_PLAYER) t = 0x0e + t;
        else if (flags & FX_HIT_GROUND) t = 9;
        break;
    case 3: case 4:           /* missiles */
        if (flags & FX_HIT_GROUND) t = 0x0c;
        else if (flags & FX_HIT_PLAYER) t = 0x11;
        else if (flags & FX_HIT_STRUCT) t = t == 3 ? 0x13 : 0x14;
        break;
    case 5:                   /* bullets */
        if (flags & FX_HIT_UNIT) t = 8;
        else if (flags & FX_HIT_GROUND) t = 9;
        else if (flags & FX_HIT_PLAYER) t = 0x12;
        break;
    case 6:                   /* PPC */
        if (flags & FX_HIT_GROUND) t = 0x15;
        break;
    case 0x0b:                /* slugs: their own handler (0x10046d40), not decoded */
        return -1;
    default:
        break;
    }
    return t;
}

/* a 0x8000 / 0xb000 card's polygons (0x10026e80), not the 0x3000 billboard: pool slot si of the type */
static void card_polys(fx_defs *d, int type, int si, const wtb_object *o, const float sc3[3])
{
    int pq, vq, cq;
    if (o->poly_count <= 0 || !(o->polys[0].color & 0x8000)) return;
    for (pq = 0; pq < o->poly_count && d->card_n[type][si] < 2; pq++) {
        const wtb_poly *pp = &o->polys[pq];
        int ci = d->card_n[type][si];
        if (pp->n < 3 || pp->n > 4) continue;
        for (vq = 0; vq < pp->n; vq++) {
            const wtb_vertex *vv = &o->verts[pp->idx[vq]];
            d->card_v[type][si][ci][vq][0] = (float)vv->x * sc3[0];
            d->card_v[type][si][ci][vq][1] = (float)vv->y * sc3[1];
            d->card_v[type][si][ci][vq][2] = (float)vv->z * sc3[2];
            d->card_uv[type][si][ci][vq][0] = (float)vv->a / 64.0f;
            d->card_uv[type][si][ci][vq][1] = (float)vv->b / 64.0f;
        }
        if (pp->n == 3) for (cq = 0; cq < 3; cq++) { d->card_v[type][si][ci][3][cq] = d->card_v[type][si][ci][2][cq]; if (cq < 2) d->card_uv[type][si][ci][3][cq] = d->card_uv[type][si][ci][2][cq]; }
        for (cq = 0; cq < 3; cq++) d->card_nrm[type][si][ci][cq] = -pp->normal[cq];
        d->card_nv[type][si][ci] = pp->n;
        d->card_n[type][si]++;
    }
}

int fx_pool_records(prj_archive *a, const char *scene, char names[][17], int max)
{
    bwd_mission m;
    int n = 0, k, q;
    if (scene && scene[0] && bwd_mission_load(a, scene, &m) == 0) {
        for (k = 0; k < m.record_count && n < max; k++)
            for (q = 0; q < m.records[k].chunk_count; q++)
                if (strcmp(m.records[k].chunks[q].tag, "XPLO") == 0 || strcmp(m.records[k].chunks[q].tag, "BTHG") == 0) {
                    snprintf(names[n++], 17, "%s", m.records[k].name);
                    break;
                }
        bwd_mission_free(&m);
    }
    if (n == 0 && max > 0) snprintf(names[n++], 17, "MW2_SHT1");
    return n;
}

int fx_wtb_sphere(const uint8_t *data, size_t len, const float scale[3], int32_t sphere[4])
{
    wtb_model m;
    if (wtb_parse(data, len, &m) != 0) return -1;

    /* GBL 0x50e60 appends ordinary WTBO blocks to one mesh. The 0x1000
     * flag starts separate LOD meshes sorted by their name suffix (0x38da0).
     * The bounds use the first mesh in that order (0x389f0). */
    int first = 0, last = 0, variants = 0;
    long nearest_lod = 0;
    for (int i = 0; i < m.object_count; i++) {
        const wtb_object *o = &m.objects[i];
        if (o->flags & 0x2000) break;   /* a new geometry on its own node */
        variants |= (o->flags & 0x1000) != 0;
        if (!variants) {
            last = i;
            continue;
        }
        const char *suffix = strchr(o->name, '_');
        const long lod = suffix && suffix[1] >= '0' && suffix[1] <= '9' ? strtol(suffix + 1, NULL, 10) : 0;
        if (i == 0 || lod < nearest_lod) {
            nearest_lod = lod;
            first = last = i;
        }
    }
    /* The last vertex of a 0x2000 block positions its attachment node. */
    if (m.objects[first].flags & 0x2000 && m.objects[first].vert_count > 0)
        m.objects[first].vert_count--;

    double minimum[3] = {HUGE_VAL, HUGE_VAL, HUGE_VAL};
    double maximum[3] = {-HUGE_VAL, -HUGE_VAL, -HUGE_VAL};
    for (int i = first; i <= last; i++)
        for (int v = 0; v < m.objects[i].vert_count; v++) {
            const wtb_vertex *point = &m.objects[i].verts[v];
            const double p[3] = {(double)point->x * scale[0], (double)point->y * scale[1], (double)point->z * scale[2]};
            for (int axis = 0; axis < 3; axis++) {
                if (p[axis] < minimum[axis]) minimum[axis] = p[axis];
                if (p[axis] > maximum[axis]) maximum[axis] = p[axis];
            }
        }
    for (int axis = 0; axis < 3; axis++)
        sphere[axis] = minimum[axis] <= maximum[axis] ? (int32_t)floor((minimum[axis] + maximum[axis]) * 0.5) : 0;
    double radius_squared = 0;
    for (int i = first; i <= last; i++)
        for (int v = 0; v < m.objects[i].vert_count; v++) {
            const wtb_vertex *point = &m.objects[i].verts[v];
            const double x = (double)point->x * scale[0] - sphere[0];
            const double y = (double)point->y * scale[1] - sphere[1];
            const double z = (double)point->z * scale[2] - sphere[2];
            const double distance_squared = x * x + y * y + z * z;
            if (distance_squared > radius_squared) radius_squared = distance_squared;
        }
    sphere[3] = (int32_t)sqrt(radius_squared);   /* 0x389f0 truncates the x87 result. */
    wtb_free(&m);
    return 0;
}

static float model_radius(prj_archive *a, int model, const float scale[3], int32_t *sphere)
{
    prj_record mr;
    int32_t bounds[4];
    const int type = prj_find_type(a, "POLY");
    if (model < 0 || type < 0 || prj_read(a, type, model, &mr) != PRJ_OK) return -1.0f;
    const int rc = fx_wtb_sphere(mr.data, mr.size, scale, bounds);
    prj_record_free(&mr);
    if (rc != 0) return -1.0f;
    if (sphere) memcpy(sphere, bounds, sizeof bounds);
    return (float)bounds[3];
}

float fx_model_radius(prj_archive *a, int model, const float scale[3])
{
    return model_radius(a, model, scale, NULL);
}

int fx_load(prj_archive *a, fx_defs *d) { return fx_load_scene(a, d, NULL); }

static void load_map_card(fx_map_card *card, const wtb_object *object, const float scale[3], int objtype, int sortkey)
{
    if (object->vert_count > 4 || object->poly_count > 2) return;
    for (int i = 0; i < object->poly_count; i++) {
        const wtb_poly *p = &object->polys[i];
        if (((p->color & 0x7000) == 0x3000 && p->n == 3) ||
            ((p->color & 0xff00) == 0x7f00 && p->n >= 3))
            card->polygons[card->poly_count++] = *p;
    }
    if (card->poly_count == 0) return;
    card->vert_count = object->vert_count;
    for (int i = 0; i < object->vert_count; i++) {
        const wtb_vertex *vertex = &object->verts[i];
        card->corners[i] = (wtb_vertex){
            .x = (int32_t)(vertex->x * scale[0]), .y = (int32_t)(vertex->y * scale[1]),
            .z = (int32_t)(vertex->z * scale[2]), .a = vertex->a, .b = vertex->b
        };
    }
    card->objtype = (objtype & 0xf0) ? objtype : objtype | 0x20; /* XPLO defaults to class 0x20 at 0x50410 */
    card->sortkey = sortkey;
}

int fx_load_scene(prj_archive *a, fx_defs *d, const char *scene)
{
    prj_record r;
    bwd_chunk *c;
    int n, k, model = -1, scale = 1, run[FX_FRAMES], nrun = 0, run_closed = 0, pr, npool;
    int pool_order = 0;
    char pool[8][17];
    float sc3[3] = {1, 1, 1};
    memset(d, 0, sizeof *d);
    for (k = 0; k < FX_TYPES; k++) d->anim[k] = -1;
    for (k = 0; k < FX_TYPES * 32; k++) {
        d->card_slot[k / 32][k % 32] = -1;
        d->card_xplo[k / 32][k % 32] = -1;
    }

    /* frames: mw2_xpl1 */
    if (prj_read_named(a, "BWD", "MW2_XPL1", &r) == 0) {
        n = bwd_chunks(r.data, r.size, NULL, 0);
        c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
        if (c) {
            bwd_chunks(r.data, r.size, c, n);
            for (k = 0; k < n; k++) {
                if (strcmp(c[k].tag, "BMPJ") == 0 && c[k].size >= 2) {
                    if (run_closed) { nrun = 0; run_closed = 0; }   /* a new run of frames */
                    if (nrun < FX_FRAMES) run[nrun++] = (uint16_t)rd16(c[k].data);
                } else if (strcmp(c[k].tag, "BMID") == 0 && c[k].size >= 2) {
                    fx_anim *an = &d->tex[(uint16_t)rd16(c[k].data) & 0x1FF];
                    memcpy(an->cel, run, sizeof run);
                    an->frames = nrun;
                    an->rate = 45;   /* engine default (0x1002d150) */
                    run_closed = 1;
                } else if (strcmp(c[k].tag, "BSEC") == 0 && c[k].size >= 4) {
                    int slot = (uint16_t)rd16(c[k].data) & 0x1FF, rate = rd16(c[k].data + 2);
                    if (rate > 0) d->tex[slot].rate = rate;
                }
            }
            free(c);
        }
        prj_record_free(&r);
    }

    /* pool objects: the mission's pool records (OBJ then XPLO) - MW2_SHT1, or the scene's own (fx_pool_records) */
    npool = fx_pool_records(a, scene, pool, 8);
    for (pr = 0; pr < npool; pr++) {
        if (prj_read_named(a, "BWD", pool[pr], &r) != 0) { if (pr == 0) return -1; continue; }
        n = bwd_chunks(r.data, r.size, NULL, 0);
        c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
        if (!c) { prj_record_free(&r); return -1; }
        bwd_chunks(r.data, r.size, c, n);
        model = -1;
        int objtype = 0, sortkey = 0;
        for (k = 0; k < n; k++) {
            if (strcmp(c[k].tag, "OBJ") == 0 && c[k].size >= 52) {
                model = (uint16_t)rd16(c[k].data + 48);
                objtype = (uint16_t)rd16(c[k].data + 44);
                sortkey = (uint16_t)rd16(c[k].data + 42);
                scale = (int32_t)(c[k].data[6] | c[k].data[7] << 8 | c[k].data[8] << 16 | (uint32_t)c[k].data[9] << 24);   /* OBJ scale x */
                if (scale < 1) scale = 1;
                {
                    int q;
                    for (q = 0; q < 3; q++) {
                        const uint8_t *d3 = c[k].data + 6 + 4 * q;
                        sc3[q] = (float)(int32_t)(d3[0] | d3[1] << 8 | d3[2] << 16 | (uint32_t)d3[3] << 24);
                        if (sc3[q] == 0) sc3[q] = 1;   /* 0x100420b0: 0 -> 1 */
                    }
                }
            }
            else if (strcmp(c[k].tag, "XPLO") == 0 && c[k].size >= 6) {
                int texslot = rd16(c[k].data + 2), type = rd16(c[k].data + 4);
                int si;
                pool_order++;
                if (type < 0 || type >= FX_TYPES) continue;
                si = d->slots[type]++;
                if (si < 32) {   /* GBL: the slot this pool object's card shows, and the one its start restarts */
                    prj_record mr;
                    d->radius[type][si] = model_radius(a, model, sc3, type == 0x0b ? d->chunk_sphere[si] : NULL);
                    d->pool_order[type][si] = pool_order;
                    d->card_xplo[type][si] = texslot >= 0 && texslot < 512 ? texslot : -1;
                    d->card_slot[type][si] = d->card_xplo[type][si];
                    if (model >= 0 && prj_read(a, prj_find_type(a, "POLY"), model, &mr) == 0) {
                        wtb_model m;
                        if (wtb_parse(mr.data, mr.size, &m) == 0) {
                            if (m.object_count > 0 && m.objects[0].poly_count > 0) {
                                const int colour = m.objects[0].polys[0].color;
                                if ((colour & 0xf000) == 0x3000)
                                    d->card_slot[type][si] = (colour >> 4) & 0xff;
                                else if ((colour & 0x7000) == 0x7000 || (colour & 0x8000))
                                    d->card_slot[type][si] = 0x100 | (colour & 0xff);
                                load_map_card(&d->map_card[type][si], &m.objects[0], sc3, objtype, sortkey);
                            }
                            wtb_free(&m);
                        }
                        prj_record_free(&mr);
                    }
                }
                if (si > 0 && si < FX_CARD_SLOTS && d->card_n[type][0] > 0 && model >= 0) {   /* a card type's later pool slot: its own model */
                    prj_record mr;
                    if (prj_read(a, prj_find_type(a, "POLY"), model, &mr) == 0) {
                        wtb_model m;
                        if (wtb_parse(mr.data, mr.size, &m) == 0 && m.object_count > 0) { card_polys(d, type, si, &m.objects[0], sc3); wtb_free(&m); }
                        prj_record_free(&mr);
                    }
                }
                if (si == 0) {
                    prj_record mr;
                    d->anim[type] = texslot >= 0 && texslot < 512 ? texslot : -1;
                    if (model >= 0 && prj_read(a, prj_find_type(a, "POLY"), model, &mr) == 0) {   /* card size */
                        wtb_model m;
                        if (wtb_parse(mr.data, mr.size, &m) == 0 && m.object_count > 0) {
                            const wtb_object *o = &m.objects[0];
                            int mnx = 1 << 30, mxx = -(1 << 30), mny = 1 << 30, mxy = -(1 << 30), v;
                            for (v = 0; v < o->vert_count; v++) {
                                if (o->verts[v].x < mnx) mnx = o->verts[v].x;
                                if (o->verts[v].x > mxx) mxx = o->verts[v].x;
                                if (o->verts[v].y < mny) mny = o->verts[v].y;
                                if (o->verts[v].y > mxy) mxy = o->verts[v].y;
                            }
                            if (o->vert_count) { d->half_w[type] = (float)(mxx - mnx) * 0.5f * (float)scale; d->half_h[type] = (float)(mxy - mny) * 0.5f * (float)scale; }
                            if (o->poly_count > 0 && (o->polys[0].color & 0xf000) == 0x3000) {   /* 0x10026fc7 -> 0x1002a8e0 */
                                int ft = -1, tp = -1, q;
                                for (q = 0; q < o->polys[0].n; q++) {
                                    const wtb_vertex *vv = &o->verts[o->polys[0].idx[q]];
                                    if (vv->a != 0) continue;
                                    if (vv->b == 0) tp = o->polys[0].idx[q]; else ft = o->polys[0].idx[q];
                                }
                                if (ft >= 0 && tp >= 0) {
                                    d->bb[type] = 1;
                                    d->bb_foot[type][0] = (float)(o->verts[ft].x * scale); d->bb_foot[type][1] = (float)(o->verts[ft].y * scale); d->bb_foot[type][2] = (float)(o->verts[ft].z * scale);
                                    d->bb_top[type][0] = (float)(o->verts[tp].x * scale); d->bb_top[type][1] = (float)(o->verts[tp].y * scale); d->bb_top[type][2] = (float)(o->verts[tp].z * scale);
                                }
                            }
                            /* the card's colour picks its texture slot: bit 15 set -> 0x100 + low byte (DEATH0,
                             * JET0, MZL0); otherwise bits 4-11 (LAS0, XPL0, PPC0, BUL0: equal to XPLO's field) */
                            if (o->poly_count > 0 && (o->polys[0].color & 0x8000)) d->anim[type] = 0x100 | (o->polys[0].color & 0xFF);
                            card_polys(d, type, 0, o, sc3);
                            wtb_free(&m);
                        }
                        prj_record_free(&mr);
                    }
                }
            }
        }
        free(c);
        prj_record_free(&r);
    }
    return 0;
}

int fx_detail_low;
int fx_spawn(fx_world *w, const fx_defs *d, int type, const float pos[3], int32_t now)
{
    int k, alive = 0, near = 0, free_i = -1, slot;
    uint32_t used = 0;
    if (type < 0 || type >= FX_TYPES || d->slots[type] <= 0 || fx_duration(type) <= 0) return -1;
    for (k = 0; k < FX_LIVE; k++) {
        const fx_live *e = &w->e[k];
        if (!e->alive) { if (free_i < 0) free_i = k; continue; }
        if (e->type != type) continue;
        alive++;
        if (e->slot >= 0 && e->slot < 32) used |= 1u << e->slot;
        if ((type < 0x17 || type > 0x21) && !(fx_flags(type) & 2)) {
                             /* 0x10045d00: neighbours of the type within 5 m (0x102485f0) - DISPLAY DETAIL high allows two
                              * (three together), low none; GBL 0x52040: also types above 0x21, not a splash type (flags 2) */
            /* GBL 0x52040: the distance as the octagonal estimate (4 max + mid + min) >> 2 of the axis offsets */
            float dx = fabsf(e->pos[0] - pos[0]), dy = fabsf(e->pos[1] - pos[1]), dz = fabsf(e->pos[2] - pos[2]), t;
            if (dx < dy) { t = dx; dx = dy; dy = t; }
            if (dx < dz) { t = dx; dx = dz; dz = t; }
            if ((dx * 4.0f + dy + dz) * 0.25f < 500.0f && ++near > (fx_detail_low ? 0 : 2)) return -1;
        }
    }
    if (alive >= d->slots[type] || free_i < 0) return -1;   /* no free pool slot of the type */
    for (slot = 0; slot < 32 && (used >> slot & 1); slot++) {}   /* 0x52040 takes the first free slot of the type. */
    if (slot == 32) return -1;
    const int pool_index = d->pool_order[type][slot] - 1;
    if ((unsigned)pool_index < FX_LIVE && !w->e[pool_index].alive) free_i = pool_index;
    w->e[free_i].slot = slot;
    w->e[free_i].type = type;
    w->e[free_i].alive = 1;
    memcpy(w->e[free_i].pos, pos, sizeof w->e[free_i].pos);
    w->e[free_i].start = now;
    w->e[free_i].end = now + fx_duration(type);
    w->e[free_i].follow = -2;
    w->e[free_i].follow_node = -1;
    w->e[free_i].has_rot = 0;
    w->e[free_i].dos_link = 0;
    fx_anim_restart(w, d->card_xplo[type][slot], now, type == 0x0a);
    return free_i;
}

int fx_adopt(fx_world *w, const fx_defs *d, const fx_live *src)
{
    int k;
    for (k = 0; k < FX_LIVE; k++)
        if (!w->e[k].alive) {
            w->e[k] = *src;
            if (src->slot >= 0 && src->slot < 32)
                fx_anim_restart(w, d->card_xplo[src->type][src->slot], src->start, src->type == 0x0a);
            return k;
        }
    return -1;
}

void fx_anim_restart(fx_world *w, int slot, int32_t now, int loop)
{
    if (slot < 0 || slot >= 512) return;
    w->epoch[slot] = now;
    /* The effect table at 0xb0d04 selects once for every XPLO except burning. */
    w->mode[slot] = loop ? 1 : 2;
}

int fx_slot_frame(const fx_defs *d, const fx_world *w, int slot, int32_t now)
{
    const fx_anim *an;
    int32_t t;
    if (slot < 0 || slot >= 512) return -1;
    an = &d->tex[slot];
    if (an->frames <= 0) return -1;
    t = now - (w && w->mode[slot] ? w->epoch[slot] : -1);   /* 0x387f9 initializes authored clocks to -1. */
    if (t < 0) t = 0;
    const int step = t / (an->rate > 0 ? an->rate : 45);
    const int frame = w && w->mode[slot] == 2 && step >= an->frames ? 0 : step % an->frames;
    return an->cel[frame];
}

void fx_update(fx_world *w, int32_t now)
{
    int k;
    for (k = 0; k < FX_LIVE; k++)
        if (w->e[k].alive && now >= w->e[k].end) w->e[k].alive = 0;
}

int fx_frame(const fx_defs *d, const fx_world *w, const fx_live *e, int32_t now)
{
    if (!e->alive) return -1;
    int slot = e->slot >= 0 && e->slot < 32 ? d->card_slot[e->type][e->slot] : d->anim[e->type];
    if (slot < 0) slot = d->anim[e->type];
    if (slot >= 0 && slot < 512 && e->type >= 0 && e->type <= 2) {
        const fx_anim *anim = &d->tex[slot];
        const int rate = anim->rate > 0 ? anim->rate : 45;
        /* The pool still owns the slot until its DOS deadline. The laser
         * impact card disappears after its animation instead of showing cel zero again. */
        if (anim->frames > 1 && (int64_t)now - e->start >= (int64_t)anim->frames * rate) return -1;
    }
    return fx_slot_frame(d, w, slot, now);
}
