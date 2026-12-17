#include "development.h"
/* mech3d.c - see mech3d.h. */
#include "mech3d.h"
#include "bwd.h"
#include "anim.h"
#include "mek.h"
#include "dos_trig.h"
#include <ctype.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_NODES 256

typedef struct {
    int     present;
    int16_t parent;
    int32_t offset[3];
    uint16_t model;
    uint8_t  dos_class;
} node;

static int32_t rd32s(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); }

static int read_geometry(prj_archive *a, const char *record, const bwd_chunk *chunks, int n, mech3d_geometry *out)
{
    prj_record mg;
    int rc = PRJ_ERR_NOT_FOUND;
    const int type = prj_find_type(a, "MGEO");
    *out = (mech3d_geometry){.twist = 90 * 65536};
    /* GBL 0x500d9 loads the MGEO referenced by the skeleton's MGDF chunk. */
    for (int k = n - 1; k >= 0; k--) {
        const bwd_chunk *c = &chunks[k];
        if (strcmp(c->tag, "MGDF") || c->size < 2) continue;
        const uint16_t id = (uint16_t)(c->data[0] | c->data[1] << 8);
        if (type >= 0 && id != UINT16_MAX) rc = prj_read(a, type, id, &mg);
        if (rc != PRJ_OK && c->size > 2) {
            char name[PRJ_NAME_LEN + 1];
            const size_t len = c->size - 2 < PRJ_NAME_LEN ? c->size - 2 : PRJ_NAME_LEN;
            memcpy(name, c->data + 2, len);
            name[len] = '\0';
            rc = prj_read_named(a, "MGEO", name, &mg);
        }
        break;
    }
    if (rc != PRJ_OK) rc = prj_read_named(a, "MGEO", record, &mg);
    if (rc != PRJ_OK) return -1;
    if (mg.size >= 4) out->height = rd32s(mg.data);
    if (mg.size >= 24) out->twist = rd32s(mg.data + 20);
    if (mg.size >= 28) out->radius = rd32s(mg.data + 24);
    const int valid = mg.size >= 4;
    prj_record_free(&mg);
    return valid ? 0 : -1;
}

int mech3d_read_geometry(prj_archive *a, const char *record, mech3d_geometry *out)
{
    prj_record skel;
    if (prj_read_named(a, "BWD", record, &skel) != PRJ_OK) return read_geometry(a, record, NULL, 0, out);
    const int n = bwd_chunks(skel.data, skel.size, NULL, 0);
    bwd_chunk *chunks = n > 0 ? calloc((size_t)n, sizeof *chunks) : NULL;
    if (chunks) bwd_chunks(skel.data, skel.size, chunks, n);
    const int rc = read_geometry(a, record, chunks, chunks ? n : 0, out);
    free(chunks);
    prj_record_free(&skel);
    return rc;
}

/* Position of node i; parents missing from a reduced set come from set 0. */
static int world_pos(const node *nodes, const node *base, int i, int32_t out[3], int depth)
{
    const node *nd;
    int k;
    if (i < 0 || i >= MAX_NODES || depth > MAX_NODES) return -1;
    nd = nodes[i].present ? &nodes[i] : (base[i].present ? &base[i] : NULL);
    if (!nd) return -1;
    if (nd->parent < 0 || nd->parent == i) {
        for (k = 0; k < 3; k++) out[k] = nd->offset[k];
        return 0;
    }
    if (world_pos(nodes, base, nd->parent, out, depth + 1) != 0) return -1;
    for (k = 0; k < 3; k++) out[k] += nd->offset[k];
    return 0;
}

int mech3d_lod;
int mech3d_dos_hips;
int world3d_density_low;
int world3d_scrg_step;
static int mech3d_load_repr(prj_archive *a, const char *record, int repr, mech3d *out);
static void mounts_local(mech3d *m);
/* The engine keeps ONE skeleton per object and a level of detail only swaps each node's geometry (3Dfx 0x10026430: node
 * table +0x08 + repr x 4 = the geometry for that representation; the node transforms stay) - so a lower representation,
 * and the cockpit set (repr 4), hang on the full model's (repr 0) node offsets, animation bindings and eye node. DOSBox:
 * the Timber Wolf's struts on its own repr-4 skeleton matched the DOS capture at IoU 0.05 (0.48 with the eye moved),
 * on the repr-0 skeleton 0.74. */
void mech3d_use_skeleton(mech3d *dst, const mech3d *src)
{
    dst->skel_count = src->skel_count;
    memcpy(dst->skel_index, src->skel_index, sizeof src->skel_index);
    memcpy(dst->skel_parent, src->skel_parent, sizeof src->skel_parent);
    memcpy(dst->skel_offset, src->skel_offset, sizeof src->skel_offset);
    dst->bind_count = src->bind_count;
    memcpy(dst->bind_node, src->bind_node, sizeof src->bind_node);
    memcpy(dst->bind_track, src->bind_track, sizeof src->bind_track);
    dst->eye_node = src->eye_node; dst->twist_node = src->twist_node; dst->pitch_node = src->pitch_node;
    dst->centre_h = src->centre_h;
    dst->unit_class = src->unit_class;
    memcpy(dst->pofo_node, src->pofo_node, sizeof src->pofo_node);
}
static int load_on_full_skeleton(prj_archive *a, const char *record, int repr, mech3d *out)
{
    mech3d full;
    if (mech3d_load_repr(a, record, repr, out) != 0) return -1;
    if (repr > 0 && mech3d_load_repr(a, record, 0, &full) == 0) {
        if (full.skel_count > 0) mech3d_use_skeleton(out, &full);
        mech3d_free(&full);
    }
    return 0;
}
int mech3d_load(prj_archive *a, const char *record, int repr, mech3d *out)
{
    if (repr == 0 && mech3d_lod > 0 && load_on_full_skeleton(a, record, mech3d_lod, out) == 0) { mounts_local(out); return 0; }   /* DISPLAY DETAIL low */
    if (mech3d_load_repr(a, record, repr, out) != 0) return -1;
    mounts_local(out);
    return 0;
}
static int mech3d_load_repr(prj_archive *a, const char *record, int repr, mech3d *out)
{
    prj_record rec;
    bwd_chunk *chunks = NULL;
    node *nodes = NULL, *root_set = NULL;
    int n, k, set = 0, prev = 0x7fff, poly_type, rc = -1, i;

    memset(out, 0, sizeof *out);
    if (prj_read_named(a, "BWD", record, &rec) != PRJ_OK) return -1;
    poly_type = prj_find_type(a, "POLY");
    n = bwd_chunks(rec.data, rec.size, NULL, 0);
    nodes = calloc(MAX_NODES, sizeof *nodes);
    root_set = calloc(MAX_NODES, sizeof *root_set);
    if (n <= 0 || !nodes || !root_set || !(chunks = calloc((size_t)n, sizeof *chunks))) goto done;
    bwd_chunks(rec.data, rec.size, chunks, n);

    /* Skeleton sets, sized by DTBL: the first holds N nodes (DTBL word 2), each
     * further detail level N-1 (they share the root), and the last, reduced set
     * whatever remains. Verified against every mech record's OBJ total. */
    {
        int per = 0, seen = 0, set_size;
        for (k = 0; k < n; k++)
            if (strcmp(chunks[k].tag, "DTBL") == 0 && chunks[k].size >= 8)
                per = chunks[k].data[4] | (chunks[k].data[5] << 8);
        if (per <= 1) goto done;
        set_size = per;
        for (k = 0; k < n; k++) {
            bwd_obj o;
            node *dst = NULL;
            if (bwd_obj_decode(&chunks[k], &o) != 0) continue;
            if (seen == set_size) { set++; seen = 0; set_size = per - 1; }
            seen++;
            if (o.index < 0 || o.index >= MAX_NODES) goto done;
            if (set == 0) dst = root_set;
            else if (set == repr) dst = nodes;
            if (!dst) continue;
            dst[o.index].present = 1;
            dst[o.index].parent = o.parent;
            memcpy(dst[o.index].offset, o.offset, sizeof o.offset);
            dst[o.index].model = o.model;
            dst[o.index].dos_class = (uint8_t)(o.objtype & 0xf0);
        }
    }
    (void)prev;
    out->repr_count = set + 1;
    if (repr < 0 || repr > set) goto done;
    if (repr == 0) memcpy(nodes, root_set, MAX_NODES * sizeof *nodes);

    for (i = 0; i < MAX_NODES; i++) {
        prj_record mr;
        mech3d_part *p;
        if (!nodes[i].present) continue;
        out->node_count++;
        if (prj_read(a, poly_type, nodes[i].model, &mr) != PRJ_OK) continue;
        if (strcasecmp(mr.name, "DUMMY") == 0) { prj_record_free(&mr); continue; }
        p = realloc(out->parts, (size_t)(out->part_count + 1) * sizeof *p);
        if (!p) { prj_record_free(&mr); goto done; }
        out->parts = p;
        p = &out->parts[out->part_count];
        memset(p, 0, sizeof *p);
        snprintf(p->model_name, sizeof p->model_name, "%s", mr.name);
        p->node = i;
        p->dos_class = nodes[i].dos_class;
        if (world_pos(nodes, root_set, i, p->pos, 0) != 0 || wtb_parse(mr.data, mr.size, &p->model) != 0) {
            prj_record_free(&mr);
            goto done;
        }
        if (p->model.object_count > 0)
            mech3d_dos_model_sphere(&p->model.objects[0], p->dos_sphere);
        prj_record_free(&mr);
        out->part_count++;
    }
    /* keep the node tree (requested set, falling back to set 0 for missing parents) */
    for (i = 0; i < MAX_NODES && out->skel_count < MECH3D_MAX_NODES; i++) {
        const node *nd = nodes[i].present ? &nodes[i] : (root_set[i].present ? &root_set[i] : NULL);
        if (!nd) continue;
        out->skel_index[out->skel_count] = (int16_t)i;
        out->skel_parent[out->skel_count] = nd->parent;
        memcpy(out->skel_offset[out->skel_count], nd->offset, sizeof nd->offset);
        out->skel_count++;
    }
    mech3d_geometry geo;
    if (read_geometry(a, record, chunks, n, &geo) == 0) out->centre_h = geo.height;
    out->unit_class = 1;
    for (k = 0; k < n; k++)
        if (!strcmp(chunks[k].tag, "GP") && chunks[k].size >= 4)
            out->unit_class = (int16_t)(chunks[k].data[2] | chunks[k].data[3] << 8);
    /* the pilot's eye node: EYEO { i16 node } (engine 0x1003eabe) */
    out->eye_node = -1;
    for (k = 0; k < n; k++)
        if (strcmp(chunks[k].tag, "EYEO") == 0 && chunks[k].size >= 2)
            out->eye_node = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8));
    for (k = 0; k < 8; k++) out->pofo_node[k] = -1;
    for (k = 0; k < n; k++)
        if (strcmp(chunks[k].tag, "POFO") == 0 && chunks[k].size >= 4) {
            int nd = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8)), sl = (int16_t)(chunks[k].data[2] | (chunks[k].data[3] << 8));
            if (sl >= 0 && sl < 8) out->pofo_node[sl] = nd;
        }
    /* damage location groups: OBJL { i16 node, i16 group } */
    for (k = 0; k < n; k++)
        if (strcmp(chunks[k].tag, "OBJL") == 0 && chunks[k].size >= 4) {
            int nodei = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8));
            int grp = (int16_t)(chunks[k].data[2] | (chunks[k].data[3] << 8));
            for (i = 0; i < out->part_count; i++) if (out->parts[i].node == nodei) { out->parts[i].group = grp; out->parts[i].objl = 1; }
        }
    /* pieces with no OBJL group (JN1DECLL / JN1DECLR: the Jenner's arm decals) belong to the location of the nearest
     * grouped piece up the node tree - they went on floating when their arm was shot off */
    for (i = 0; i < out->part_count; i++) {
        int nd = out->parts[i].node, depth;
        if (out->parts[i].group) continue;
        for (depth = 0; depth < MECH3D_MAX_NODES && nd >= 0 && !out->parts[i].group; depth++) {
            int q, par = -1;
            for (q = 0; q < out->skel_count; q++) if (out->skel_index[q] == nd) { par = out->skel_parent[q]; break; }
            if (par < 0 || par == nd) break;
            for (q = 0; q < out->part_count; q++) if (out->parts[q].node == par && out->parts[q].group > 0) { out->parts[i].group = out->parts[q].group; break; }
            nd = par;
        }
    }
    /* torso node for twisting: the node carrying the cockpit/torso part (*_HEAD) */
    out->twist_node = -1;
    for (i = 0; i < out->part_count; i++) {
        size_t nl = strlen(out->parts[i].model_name);
        if (nl >= 5 && strcasecmp(out->parts[i].model_name + nl - 5, "_HEAD") == 0) { out->twist_node = out->parts[i].node; break; }
    }
    /* THNG { i16 node, .. }: the loader lists them (GBL 0x4fd31 -> 0x1654a0) and a unit's controller takes them in order
     * (0x4f4a0): the first is the node turned by the twist (mechs 0x26a63 / 0x27a96: the *_HEAD part's node), the second
     * the gun node a turret pitches (0x2eee2 / 0x2f08b: 0x1e350(+0x64, pitch, 0, 0)). TURRETB has no *_HEAD part: its
     * body and guns never turned, so its eye (the aim ray) and mounts stayed on the base's heading */
    out->pitch_node = -1;
    {
        int q, c2 = 0;
        for (q = 0; q < n; q++)
            if (strcmp(chunks[q].tag, "THNG") == 0 && chunks[q].size >= 2) {
                int nd = (int16_t)(chunks[q].data[0] | (chunks[q].data[1] << 8));
                if (c2 == 0 && out->twist_node < 0) out->twist_node = nd;
                if (c2 == 1) out->pitch_node = nd;
                c2++;
            }
    }
    /* Animation, gait sound and TSK bindings "node;70,flags,track". */
    out->footstep_sound = 0x103;
    for (k = 0; k < n; k++) {
        const bwd_chunk *c = &chunks[k];
        if (strcmp(c->tag, "ANIM") == 0 && c->size >= 2) out->anim_id = c->data[0] | (c->data[1] << 8);
        if (strcmp(c->tag, "ASND") == 0 && c->size >= 2) {
            out->footstep_sound = (int16_t)(c->data[0] | (c->data[1] << 8));
            /* GBL 0x4f771 resolves the name when no numeric ID is stored. */
            if (out->footstep_sound == -1 && memchr(c->data + 2, 0, (size_t)c->size - 2)) {
                const int snds = prj_find_type(a, "SNDS");
                if (snds >= 0) out->footstep_sound = prj_find_id(a, snds, (const char *)c->data + 2);
            }
        }
        if (strcmp(c->tag, "TSK") == 0 && c->size > 6 && out->bind_count < MECH3D_MAX_BINDS) {
            char txt[64];
            size_t l = c->size - 6 < sizeof txt - 1 ? c->size - 6 : sizeof txt - 1;
            int nodei, cmd, flags, track;
            memcpy(txt, c->data + 6, l);
            txt[l] = '\0';
            if (sscanf(txt, "%d;%d,%d,%d", &nodei, &cmd, &flags, &track) == 4) {
                out->anim_rate = cmd;   /* ticks per key (engine 0x1000dec0 "%ld,%d,%d"): 70 Timber Wolf, 45 Kit Fox, 37 Firemoth */
                out->bind_node[out->bind_count] = (int16_t)nodei;
                out->bind_track[out->bind_count] = (int16_t)track;
                out->bind_count++;
            }
        }
    }
    /* a skeleton whose every node is the DUMMY model (DUMBTURT, BWD 1966: the invisible armed turrets of BRANUST1-4,
     * ZACKUST1-4 / ZACKENT1-4, TIM_ENT1) loads with its nodes, mounts (POFO) and eye: the engine spawns such a unit (it
     * has no "visible parts" test; DOSBox BRANSCN1 E_bran2_12: the idle player is shot from inside the station). Base
     * behaviour as well (the loader is shared); ASSUMED: with no parts it cannot be struck (what the engine uses for a
     * DUMMY model's collision was not traced) */
    rc = (out->part_count > 0 || out->node_count > 0) ? 0 : -1;
done:
    if (rc != 0) mech3d_free(out);
    free(chunks);
    free(nodes);
    free(root_set);
    prj_record_free(&rec);
    return rc;
}

void mech3d_free(mech3d *m)
{
    int i;
    for (i = 0; i < m->part_count; i++) { wtb_free(&m->parts[i].model); free(m->parts[i].hull); }
    free(m->parts);
    memset(m, 0, sizeof *m);
}

/* ---- world objects ----------------------------------------------------------- */

#include <math.h>
#include "simmath.h"   /* (atan2f the same on every build) */

typedef struct {
    int     present;
    int16_t parent;
    int32_t offset[3];
    float   yaw;
    uint16_t model;
    int coll;
    int objtype;
    int sortkey;
    int colour_task;
    int waits;    /* 1 a GT entry's destroyed variant, 2 under one: hidden until the swap */
    int32_t scale[3], rot[3];
} wnode;

static void dos_matmul(int32_t out[9], const int32_t a[9], const int32_t b[9]);

/* Return 1 with the full matrix if any ancestor has pitch or roll. */
static int wpos(const wnode *n, int i, float out[3], float *yaw, int32_t rotation[9], int depth)
{
    float pp[3], py, c, s;
    if (i < 0 || i >= MAX_NODES * 4 || !n[i].present || depth > 64) return -1;
    const int parent = n[i].parent;
    const int tilted = n[i].rot[0] != 0 || n[i].rot[2] != 0;
    if (parent < 0 || parent >= MAX_NODES * 4 || parent == i || !n[parent].present) {
        out[0] = (float)n[i].offset[0]; out[1] = (float)n[i].offset[1]; out[2] = (float)n[i].offset[2];
        *yaw = n[i].yaw;
        if (tilted) dos_rotation(n[i].rot[0], n[i].rot[1], n[i].rot[2], rotation);
        return tilted;
    }
    const int parent_tilted = wpos(n, parent, pp, &py, rotation, depth + 1);
    if (parent_tilted < 0) return -1;
    *yaw = py + n[i].yaw;
    if (tilted || parent_tilted) {
        int32_t local[9];
        if (!parent_tilted) dos_rotation(0, (int32_t)lrintf(py * 65536.0f), 0, rotation);
        for (int k = 0; k < 3; k++) {
            const int32_t *row = rotation + 3 * k;
            out[k] = pp[k] + (float)dos_r29((int64_t)row[0] * n[i].offset[0] +
                                          (int64_t)row[1] * n[i].offset[1] +
                                          (int64_t)row[2] * n[i].offset[2]);
        }
        dos_rotation(n[i].rot[0], n[i].rot[1], n[i].rot[2], local);
        dos_matmul(rotation, rotation, local);
        return 1;
    }
    c = cosf(py * 3.14159265f / 180.0f);
    s = sinf(py * 3.14159265f / 180.0f);
    out[0] = pp[0] + c * (float)n[i].offset[0] + s * (float)n[i].offset[2];
    out[1] = pp[1] + (float)n[i].offset[1];
    out[2] = pp[2] - s * (float)n[i].offset[0] + c * (float)n[i].offset[2];
    return 0;
}

int world3d_append(prj_archive *a, const char *record, int with_damaged, mech3d *out)
{
    prj_record rec;
    bwd_chunk *chunks = NULL;
    wnode *nodes = NULL;
    int n, k, i, poly_type, rc = -1, max = MAX_NODES * 4, scrg_obj = -1, marker;

    if (prj_read_named(a, "BWD", record, &rec) != PRJ_OK) return -1;
    poly_type = prj_find_type(a, "POLY");
    n = bwd_chunks(rec.data, rec.size, NULL, 0);
    nodes = calloc((size_t)max, sizeof *nodes);
    if (n <= 0 || !nodes || !(chunks = calloc((size_t)n, sizeof *chunks))) goto done;
    bwd_chunks(rec.data, rec.size, chunks, n);
    for (k = 0; k < n; k++) {
        bwd_tsk task;
        bwd_obj o;
        if (bwd_tsk_decode(&chunks[k], &task) == 0 && task.type == 1 && task.node >= 0 && task.node < max)
            nodes[task.node].colour_task = 1;
        if (bwd_obj_decode(&chunks[k], &o) != 0 || o.index < 0 || o.index >= max) continue;
        nodes[o.index].present = 1;
        nodes[o.index].parent = o.parent;
        memcpy(nodes[o.index].offset, o.offset, sizeof o.offset);
        nodes[o.index].yaw = (float)o.rotation[1] / 65536.0f;
        nodes[o.index].model = o.model;
        nodes[o.index].coll = o.coll;
        nodes[o.index].objtype = o.objtype;
        nodes[o.index].sortkey = o.sortkey;
        memcpy(nodes[o.index].scale, o.scale, sizeof o.scale);
        memcpy(nodes[o.index].rot, o.rotation, sizeof o.rotation);
    }
    {   /* a destructible thing's destroyed variant (GT +2) and everything under it wait for the swap, whatever their
         * models are called (the engine creates no destroyed variant until its thing is destroyed: flagged 0x800 in the
         * thing table, 0x10024fe0 -> 0x10025450). Followed by OBJ index through the parent links, so a child of a dummy
         * node (no part of its own) waits too. GBL: BRANARE1's reactors (VA1RMCR*), FRANARE1's aerofighters, JEEH's
         * dropships, ZACKARE2's carrier were drawn and collided from the start, inside their intact objects */
        int q, d2;
        for (k = 0; k < n; k++)
            if (strcmp(chunks[k].tag, "GT") == 0 && chunks[k].size >= 4) {
                int b = (int16_t)(chunks[k].data[2] | chunks[k].data[3] << 8);
                if (b >= 0 && b < max && nodes[b].present) nodes[b].waits = 1;
            }
        for (q = 0; q < max; q++) {
            int j = q;
            if (!nodes[q].present || nodes[q].waits) continue;
            for (d2 = 0; d2 < 64 && j >= 0 && j < max && nodes[j].present; d2++, j = nodes[j].parent)
                if (nodes[j].waits) { nodes[q].waits = 2; break; }
        }
    }
    {   /* SCRG {i16 object}: the record's scrub patch (engine 0x1003e693 -> 0x100113f0, DOS 0x4ed5b -> 0x1f120) */
        int sc = -1;
        for (k = 0; k < n; k++) if (strcmp(chunks[k].tag, "SCRG") == 0 && chunks[k].size >= 2) sc = (int16_t)(chunks[k].data[0] | chunks[k].data[1] << 8);
        scrg_obj = sc >= 0 && sc < max && nodes[sc].present ? sc : -1;
    }
    for (i = 0; i < max; i++) {
        prj_record mr;
        mech3d_part *p;
        float pos[3], yaw;
        if (!nodes[i].present) continue;
        out->node_count++;
        if (prj_read(a, poly_type, nodes[i].model, &mr) != PRJ_OK) continue;
        const int dummy = strcasecmp(mr.name, "DUMMY") == 0;
        const int placeholder = dummy || strncasecmp(mr.name, "S_1DUMMY", 8) == 0;
        marker = 0;
        if (dummy && !nodes[i].colour_task) {
            /* a DUMMY object that a GT chunk makes a thing with a class (+0x12): the engine creates it like any thing
             * (0x36ea0, the GT 0x4e5a0 attaches it to the nodes naming its record) and a path task moves it - an invisible
             * point. Kept as a part with no faces and no collision (ASSUMED: the DUMMY model's one-vertex face draws
             * nothing and stops nothing). The only one in the GBL data: ZACKARE3, the "target" point that loops over the
             * JumpShip's deck - the fighters' (ZACKENS1) and the Jaguar turrets' (ZACKENT1-4) destroy order */
            for (k = 0; k < n && !marker; k++)
                if (strcmp(chunks[k].tag, "GT") == 0 && chunks[k].size >= 20 &&
                    (int16_t)(chunks[k].data[0] | chunks[k].data[1] << 8) == i && (chunks[k].data[18] | chunks[k].data[19]))
                    marker = 1;
        }
        /* JEEH's dropships use colour tasks to animate DUMMY's point face as a running light. */
        if ((placeholder && !nodes[i].colour_task && !marker) || mr.size == 0 ||
            (!with_damaged && (strncasecmp(mr.name, "SA", 2) == 0 || nodes[i].waits))) { prj_record_free(&mr); continue; }
        int32_t rotation[9];
        const int tilted = wpos(nodes, i, pos, &yaw, rotation, 0);
        if (tilted < 0) { prj_record_free(&mr); continue; }
        p = realloc(out->parts, (size_t)(out->part_count + 1) * sizeof *p);
        if (!p) { prj_record_free(&mr); goto done; }
        out->parts = p;
        p = &out->parts[out->part_count];
        memset(p, 0, sizeof *p);
        snprintf(p->model_name, sizeof p->model_name, "%s", mr.name);
        p->pos[0] = (int32_t)lrintf(pos[0]); p->pos[1] = (int32_t)lrintf(pos[1]); p->pos[2] = (int32_t)lrintf(pos[2]);
        p->yaw = yaw;
        if (tilted) {
            /* The OBJ loader passes all three angles through 0x3c31b. */
            p->has_rot = 1;
            for (int axis = 0; axis < 9; axis++) p->rot[axis] = (float)rotation[axis] / (1 << 29);
        }
        p->node = -1;
        p->coll = placeholder ? 4 : nodes[i].coll;
        p->objtype = nodes[i].objtype;
        p->dos_sort = nodes[i].sortkey & 7;
        snprintf(p->rec, sizeof p->rec, "%.10s", record);
        p->obj_index = i;
        p->parent_obj = nodes[i].parent;
        p->hidden = with_damaged && (strncasecmp(mr.name, "SA", 2) == 0 || nodes[i].waits);   /* destroyed variants wait (GT B) */
        /* the projectile / effect pool (MW2_SHT1: lasers, bullets, explosion and PPC cards at 0,0,0) is never linked into
         * the world until used (the front end draws shots and effects itself): its cards were drawn at the map origin */
        if (strncasecmp(record, "MW2_SHT", 7) == 0) p->hidden = 1;
        /* (GBL: a scene's own pool record - PETESCN1's petesht1, BRAN / ZACK zackSHT1, TEAL tealsht1: "xxxxSHTn" - the same) */
        if (strlen(record) == 8 && strncasecmp(record + 4, "SHT", 3) == 0 && record[7] >= '0' && record[7] <= '9') p->hidden = 1;
        /* OBJECT DENSITY: the type 0xc0 objects come and go (engine 0x1000de50 unlinks / relinks them; Combat Variables
         * and the in-game menu) - loaded always, hidden while it is LOW */
        p->facing = (nodes[i].objtype & 0xf0) == 0x10 || (nodes[i].objtype & 0xf0) == 0x60;   /* (see mech3d.h) */
        p->sparse = (nodes[i].objtype & 0xf0) == 0xc0;
        if (p->sparse && world3d_density_low) p->hidden = 1;
        if (wtb_parse(mr.data, mr.size, &p->model) != 0) { prj_record_free(&mr); continue; }
        prj_record_free(&mr);
        if (marker) {   /* the point only: its vertex (0, 0, 0) stays, its one-vertex face goes; no collision */
            int ob;
            for (ob = 0; ob < p->model.object_count; ob++) p->model.objects[ob].poly_count = 0;
            p->coll = 4;
        }
        {   /* the OBJ scale (payload +6, three i32, whole units; 0 counts as 1): the engine builds each world object's model
             * with its vertices multiplied by it (3Dfx 0x10025450 -> 0x100420b0, then 0x10042140 loads each vertex as x scale + offset;
             * DOS 0x36480 -> 0x4fea0, 0x4fef0 integer x scale). MARO's fire / smoke cards are 4-6 x their model (FIR1_3 scale 4:
             * 55 x 48 m), the training mountains 3 x taller (TRNJARE2 1 3 1), PROVMTN2's 0xc0 copies mirrored (1 -2 1) */
            int sx = nodes[i].scale[0] ? nodes[i].scale[0] : 1, sy = nodes[i].scale[1] ? nodes[i].scale[1] : 1;
            int sz = nodes[i].scale[2] ? nodes[i].scale[2] : 1, ob, q;
            p->obj_scale[0] = sx; p->obj_scale[1] = sy; p->obj_scale[2] = sz;
            memcpy(p->obj_offset, nodes[i].offset, sizeof p->obj_offset);
            memcpy(p->obj_rot, nodes[i].rot, sizeof p->obj_rot);
            if (sx != 1 || sy != 1 || sz != 1)
                for (ob = 0; ob < p->model.object_count; ob++)
                    for (q = 0; q < p->model.objects[ob].vert_count; q++) {
                        wtb_vertex *v = &p->model.objects[ob].verts[q];
                        v->x *= sx; v->y *= sy; v->z *= sz;
                    }
        }
        if ((p->coll == 6 || (p->objtype & 0xf0) == 0x10) && p->model.object_count > 0)
            mech3d_dos_model_sphere(&p->model.objects[0], p->dos_sphere);
        p->scrg = scrg_obj >= 0;   /* the patch object and its children (the 3 x 3 tiles) */
        if (i == scrg_obj && p->model.object_count) {   /* the grid step from the patch model's x / z extent (0x100113f0) */
            const wtb_object *o = &p->model.objects[0];
            int q, mnx = 1 << 30, mxx = -(1 << 30), mnz = 1 << 30, mxz = -(1 << 30), e;
            for (q = 0; q < o->vert_count; q++) {
                if (o->verts[q].x < mnx) mnx = o->verts[q].x;
                if (o->verts[q].x > mxx) mxx = o->verts[q].x;
                if (o->verts[q].z < mnz) mnz = o->verts[q].z;
                if (o->verts[q].z > mxz) mxz = o->verts[q].z;
            }
            e = mxx - mnx > mxz - mnz ? mxx - mnx : mxz - mnz;
            if (e > 0) world3d_scrg_step = ((e >> 14) + 1) * 0x4000;   /* the object's +4 (first child) non-zero branch: every SCRG object has its 8 tiles as children */
        }
        if (p->model.object_count) {   /* flat pieces lying in the ground plane (T_1LINE, T_1SPOTA ...) raised 4 cm */
            const wtb_object *o = &p->model.objects[0];
            int q, flat = o->vert_count > 2;
            for (q = 1; q < o->vert_count && flat; q++) if (o->verts[q].y != o->verts[0].y) flat = 0;
            if (flat) {
                /* only the T_1... pieces (the training base's dropship shadows) - other flat pieces are real surfaces
                 * (TL1SIDWK a sidewalk, V_AFLAM* flames ...) */
                /* (the T_1 pieces had been drawn as translucent shadows: the engine has no shadow pass - they are
                 * painted pad / runway markings, type-1 colour 0x1c70, drawn flat in palette 0xcf; see glr) */
                if (p->pos[1] + o->verts[0].y <= 2 && p->pos[1] + o->verts[0].y >= -2) p->pos[1] += 4;
            }
        }
        if (mw2_development_env("MW2_DEBUG_WORLD")) fprintf(stderr, "world %s obj %d %s at %d,%d,%d type 0x%x\n", record, i, p->model_name, p->pos[0], p->pos[1], p->pos[2], (unsigned)p->objtype);   /* tests */
        out->part_count++;
    }
    {   /* a destroyed variant's children (its SCD / SCE chunks) wait with it: hidden while any ancestor is hidden */
        int q, first = 0, changed = 1;
        for (q = 0; q < out->part_count; q++) if (strcmp(out->parts[q].rec, record) == 0) { first = q; break; }
        while (changed) {
            changed = 0;
            for (q = first; q < out->part_count; q++) {
                mech3d_part *c = &out->parts[q];
                int j;
                if (c->hidden || c->parent_obj < 0 || strcmp(c->rec, record) != 0) continue;
                for (j = first; j < out->part_count; j++)
                    if (out->parts[j].obj_index == c->parent_obj && strcmp(out->parts[j].rec, record) == 0) {
                        if (out->parts[j].hidden) { c->hidden = 1; changed = 1; }
                        break;
                    }
            }
        }
    }
    rc = 0;
done:
    free(chunks);
    free(nodes);
    prj_record_free(&rec);
    return rc;
}

/* BLKX (36 bytes, in world records before an INCL): the included block's placement - i32 scale x / y / z (always 1),
 * i32 pitch / yaw / roll in 16.16 degrees (engine 0x10024e90: x DAT_10247678 = 1/65536; only yaw used: 0, +-45, +-90,
 * 270, 359), i32 x / y / z. E.g. YELLWLD1 sets its terrain tiles 90 m down (y -9000) and its firebase block at Nav Zeta.
 * The included record's BLK (0x10024ba0) takes it: its matrix turns about the centre of the BLK's box {i32 x, y, z,
 * w, h, d} (a negative size counts down from the corner) and then moves by the offset - p' = R(p - c) + t + c (built
 * T(-c), R, T(t), T(c) with 0x1002f380 / 0x1002ef10) - and the enclosing blocks' matrices follow, so nested blocks
 * compose along the include chain. */
typedef struct { char name[11]; float yaw, t[3]; int set; } blk_place;
/* the centre (x, z) of a record's first BLK box (0x10024ba0: size < 0 -> corner + size, size = -size; centre x 0.5);
 * 0 when the record has none */
static int blk_centre(const bwd_mission *m, const char *name, float c[2])
{
    int r, k;
    for (r = 0; r < m->record_count; r++) {
        if (strcasecmp(m->records[r].name, name) != 0) continue;
        for (k = 0; k < m->records[r].chunk_count; k++) {
            const bwd_chunk *b = &m->records[r].chunks[k];
            if (strcmp(b->tag, "BLK") == 0 && b->size >= 24) {
                int32_t x0 = rd32s(b->data), z0 = rd32s(b->data + 8), w = rd32s(b->data + 12), d = rd32s(b->data + 20);
                if (w < 0) { x0 += w; w = -w; }
                if (d < 0) { z0 += d; d = -d; }
                c[0] = ((float)x0 + (float)x0 + (float)w) * 0.5f;
                c[1] = ((float)z0 + (float)z0 + (float)d) * 0.5f;
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

int world3d_mission(prj_archive *a, const char *scene, int with_damaged, mech3d *out)
{
    bwd_mission m;
    int i, k, used = 0, nb = 0;
    blk_place *bp;
    if (bwd_mission_load(a, scene, &m) != 0) return -1;
    bp = calloc((size_t)(m.record_count > 0 ? m.record_count : 1) * 8, sizeof *bp);
    /* the placements: each record's BLKX -> the next INCL's record, composed with the including record's own */
    for (i = 0; bp && i < m.record_count; i++) {
        const bwd_record *r = &m.records[i];
        float pyaw = 0, pt[3] = {0, 0, 0};
        int have = 0, q;
        const uint8_t *bx = NULL;
        for (q = 0; q < nb; q++) if (strcasecmp(bp[q].name, r->name) == 0) { pyaw = bp[q].yaw; memcpy(pt, bp[q].t, sizeof pt); break; }
        for (k = 0; k < r->chunk_count; k++) {
            const bwd_chunk *c = &r->chunks[k];
            if (strcmp(c->tag, "BLKX") == 0 && c->size >= 36) { bx = c->data; have = 1; }
            else if (strcmp(c->tag, "INCL") == 0) {
                uint16_t id;
                char nm[11];
                /* BLKX (0x10024e90) only stores a pending placement (DAT_1024dad0..daf0); the next BLK chunk processed
                 * (0x10024ba0) takes it and resets it (from DAT_1024daf8). INCL (0x10042c60) processes the included record
                 * there and then (0x1003de10, depth first, again for every INCL), so an included record with no BLK leaves
                 * it pending - it is neither turned nor moved. The one such case in either archive, PINKSCN1's second
                 * pinkscri (yaw 90, offset 354960 0 410427), is the scene's last chunk: nothing takes it. (Its scrub patch is
                 * placed by 0x10011570 at the camera's grid point, absolute, either way.) */
                float cc[2];
                if (bwd_incl(c, &id, nm) == 0 && have && nb < m.record_count * 8 && blk_centre(&m, nm, cc)) {
                    float yaw = (float)rd32s(bx + 16) / 65536.0f, x = (float)rd32s(bx + 24), y = (float)rd32s(bx + 28), z = (float)rd32s(bx + 32);
                    float h = pyaw * 3.14159265f / 180.0f;
                    blk_place *e = &bp[nb++];
                    snprintf(e->name, sizeof e->name, "%s", nm);
                    if (yaw != 0) {   /* turned about the block's centre: t + c - R c */
                        float hy = yaw * 3.14159265f / 180.0f, cy = cosf(hy), sy = sinf(hy);
                        x += cc[0] - (cy * cc[0] + sy * cc[1]);
                        z += cc[1] - (-sy * cc[0] + cy * cc[1]);
                    }
                    e->yaw = pyaw + yaw;   /* the parent's turn, then its offset */
                    e->t[0] = pt[0] + cosf(h) * x + sinf(h) * z;
                    e->t[1] = pt[1] + y;
                    e->t[2] = pt[2] - sinf(h) * x + cosf(h) * z;
                    e->set = 1;
                }
                have = 0;
            }
        }
    }
    for (i = 0; i < m.record_count; i++) {
        int objs = 0, repr = 0, first = out->part_count, q;
        if (m.records[i].external) continue;
        for (k = 0; k < m.records[i].chunk_count; k++) {
            if (strcmp(m.records[i].chunks[k].tag, "OBJ") == 0) objs++;
            else if (strcmp(m.records[i].chunks[k].tag, "REPR") == 0) repr++;
        }
        if (objs == 0 || repr) continue;
        if (world3d_append(a, m.records[i].name, with_damaged, out) == 0) used++;
        for (q = 0; bp && q < nb; q++)
            if (bp[q].set && strcasecmp(bp[q].name, m.records[i].name) == 0) {
                float h = bp[q].yaw * 3.14159265f / 180.0f, ch = cosf(h), sh = sinf(h);
                int pi;
                for (pi = first; pi < out->part_count; pi++) {
                    mech3d_part *p = &out->parts[pi];
                    float x = (float)p->pos[0], z = (float)p->pos[2];
                    p->pos[0] = (int32_t)lrintf(ch * x + sh * z + bp[q].t[0]);
                    p->pos[1] = (int32_t)lrintf((float)p->pos[1] + bp[q].t[1]);
                    p->pos[2] = (int32_t)lrintf(-sh * x + ch * z + bp[q].t[2]);
                    if (bp[q].yaw != 0) {
                        if (p->has_rot) {   /* R = Ryaw * R */
                            float R[9];
                            int c3;
                            memcpy(R, p->rot, sizeof R);
                            for (c3 = 0; c3 < 3; c3++) {
                                p->rot[c3] = ch * R[c3] + sh * R[6 + c3];
                                p->rot[6 + c3] = -sh * R[c3] + ch * R[6 + c3];
                            }
                        }
                        p->yaw += bp[q].yaw;
                    }
                }
                break;
            }
    }
    free(bp);
    bwd_mission_free(&m);
    return used;
}

/* Formation member offsets (FTBL chunk): char name[16], the leader's slot { i32 x, i32 z, i32 yaw 16.16 }, then per
 * follower { i32 x, i32 z, i32 yaw 16.16 } (made relative to the leader's slot). Looked up by name in the
 * mission's records first, then the shared FORMATNS record. */
typedef struct { int found; float leader_yaw; int count; int32_t x[16], z[16]; float yaw[16]; } formation;

static int ftbl_match(const bwd_chunk *c, const char *name, formation *f)
{
    char nm[17];
    size_t k, n;
    if (strcmp(c->tag, "FTBL") != 0 || c->size < 28) return 0;
    memcpy(nm, c->data, 16); nm[16] = '\0';
    if (strcasecmp(nm, name) != 0) return 0;
    f->found = 1;
    f->leader_yaw = (float)(int32_t)((uint32_t)c->data[24] | ((uint32_t)c->data[25] << 8) | ((uint32_t)c->data[26] << 16) | ((uint32_t)c->data[27] << 24)) / 65536.0f;
    n = (c->size - 28) / 12;
    if (n > 16) n = 16;
    {   /* bytes 16..27 are the leader's own slot {x, z, heading}; GBL 0x2b2d0 subtracts the leader slot's x / z from
         * every slot, so a formation stored in map coordinates (BROW's turret, GOLD's Block, GREY's greytur1) is
         * relative to the leader - FORMATNS's stock ones have the leader at 0, 0 */
        const uint8_t *q0 = c->data + 16;
        int32_t lx = (int32_t)((uint32_t)q0[0] | ((uint32_t)q0[1] << 8) | ((uint32_t)q0[2] << 16) | ((uint32_t)q0[3] << 24));
        int32_t lz = (int32_t)((uint32_t)q0[4] | ((uint32_t)q0[5] << 8) | ((uint32_t)q0[6] << 16) | ((uint32_t)q0[7] << 24));
        for (k = 0; k < n; k++) {
            const uint8_t *q = c->data + 28 + k * 12;
            f->x[k] = (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24)) - lx;
            f->z[k] = (int32_t)((uint32_t)q[4] | ((uint32_t)q[5] << 8) | ((uint32_t)q[6] << 16) | ((uint32_t)q[7] << 24)) - lz;
        }
    }
    for (k = 0; k < n; k++) {
        const uint8_t *q = c->data + 28 + k * 12;
        f->yaw[k] = (float)(int32_t)((uint32_t)q[8] | ((uint32_t)q[9] << 8) | ((uint32_t)q[10] << 16) | ((uint32_t)q[11] << 24)) / 65536.0f;
    }
    f->count = (int)n;
    return 1;
}

static void find_formation(prj_archive *a, const bwd_mission *m, const char *name, formation *f)
{
    int i, k;
    prj_record rec;
    memset(f, 0, sizeof *f);
    for (i = 0; i < m->record_count && !f->found; i++)
        for (k = 0; k < m->records[i].chunk_count && !f->found; k++) ftbl_match(&m->records[i].chunks[k], name, f);
    if (!f->found && prj_read_named(a, "BWD", "FORMATNS", &rec) == PRJ_OK) {
        int n = bwd_chunks(rec.data, rec.size, NULL, 0);
        bwd_chunk *c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
        if (c) {
            bwd_chunks(rec.data, rec.size, c, n);
            for (k = 0; k < n && !f->found; k++) ftbl_match(&c[k], name, f);
            free(c);
        }
        prj_record_free(&rec);
    }
}

int world3d_formation(prj_archive *a, const char *name, int slot, float *x, float *z)
{
    formation f;
    bwd_mission none;
    float ly, c, sn;
    memset(&none, 0, sizeof none);
    find_formation(a, &none, name, &f);
    if (!f.found || slot < 1 || slot - 1 >= f.count) return -1;
    ly = f.leader_yaw * 3.14159265f / 180.0f;   /* slot relative to the leader's facing, as world3d_actors stores it */
    c = cosf(ly); sn = sinf(ly);
    *x = c * (float)f.x[slot - 1] - sn * (float)f.z[slot - 1];
    *z = sn * (float)f.x[slot - 1] + c * (float)f.z[slot - 1];
    return 0;
}

int world3d_actors(prj_archive *a, const char *scene, world_actor **actors, int *count)
{
    *actors = NULL;
    *count = 0;
    bwd_mission m;
    const bwd_record *scn = NULL;
    const bwd_chunk *tables[64] = {0};
    int ntables = 0, i, k, per_table[64], bwd_type = prj_find_type(a, "BWD");
    const int mek_type = prj_find_type(a, "MEK");

    if (bwd_mission_load(a, scene, &m) != 0) return -1;
    for (i = 0; i < m.record_count; i++)
        if (strcasecmp(m.records[i].name, scene) == 0) scn = &m.records[i];
    char star[64][17];
    int star_tex[64], star_all[64], nstar_set = 0;
    memset(star, 0, sizeof star);
    memset(star_tex, 0, sizeof star_tex);
    if (scn)
        for (k = 0; k < scn->chunk_count; k++) {
            if (strcmp(scn->chunks[k].tag, "MTBL") == 0 && scn->chunks[k].size >= 4) {
                /* by the table number at +0 (what a unit's GPS table names, as mtbl_logic_init does), not by the chunk's
                 * place in the record: SABLSCN1 stores table 6 second, so every later group took the table before it */
                uint32_t tn = (uint32_t)scn->chunks[k].data[0] | (uint32_t)scn->chunks[k].data[1] << 8 |
                              (uint32_t)scn->chunks[k].data[2] << 16 | (uint32_t)scn->chunks[k].data[3] << 24;
                if (tn < 64) { tables[tn] = &scn->chunks[k]; if ((int)tn + 1 > ntables) ntables = (int)tn + 1; }
            }
            /* STAR: per state table, 24-byte entries { u32, u32, char formation[16] } */
            if (strcmp(scn->chunks[k].tag, "STAR") == 0) {
                size_t e;
                nstar_set = 1;
                for (e = 0; e < 64 && (e + 1) * 24 <= scn->chunks[k].size; e++) {
                    const uint8_t *q = scn->chunks[k].data + e * 24;
                    memcpy(star[e], q + 8, 16);
                    star_tex[e] = (int)((uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24);
                    star_all[e] = (int)((uint32_t)q[4] | (uint32_t)q[5] << 8 | (uint32_t)q[6] << 16 | (uint32_t)q[7] << 24);
                    if (mw2_development_env("MW2_DEBUG_STARALL")) fprintf(stderr, "star %d %.16s alliance %d tex %d\n", (int)e, star[e], star_all[e], star_tex[e]);
                }
            }
        }
    memset(per_table, 0, sizeof per_table);

    for (i = 0; i < m.record_count; i++) {
        for (k = 0; k < m.records[i].chunk_count; k++) {
            bwd_gps g;
            uint16_t start_id;
            const char *start_name, *skel;
            int r2, c2, found = 0;
            bwd_navpoint nav;
            mech3d piece;
            if (bwd_gps_decode(&m.records[i].chunks[k], &g) != 0) continue;
            if (g.is_player) {   /* the human player's GPS (+0x0e == 0, engine 0x1003f36b: whatever record holds it - the
                                  * shell's USERSTAR slot 0 in the campaign / Instant Action, the mission's own TNx#USS1
                                  * in Cadet Training) is the player, never an actor. The player leads the star (engine:
                                  * starmates' "my leader" 0x2201 is the player), so the starmates take follower slots 1, 2.. */
                if (g.table >= 0 && g.table < 64) per_table[g.table]++;
                continue;
            }
            if (g.table < 0 || g.table >= ntables || !tables[g.table] || tables[g.table]->size < 106) continue;
            start_id = (uint16_t)(tables[g.table]->data[102] | (tables[g.table]->data[103] << 8));
            start_name = prj_symbol_name(a, bwd_type, -1); /* placeholder, resolved below */
            start_name = NULL;
            for (r2 = 0; r2 < prj_symbol_count(a, bwd_type); r2++)
                if (prj_symbol_id(a, bwd_type, r2) == start_id) { start_name = prj_symbol_name(a, bwd_type, r2); break; }
            if (!start_name) continue;
            /* the start record's nav point (it is part of the mission tree) */
            for (r2 = 0; r2 < m.record_count && !found; r2++) {
                if (strcasecmp(m.records[r2].name, start_name) != 0) continue;
                for (c2 = 0; c2 < m.records[r2].chunk_count; c2++)
                    if (bwd_navp(&m.records[r2].chunks[c2], &nav) == 0) { found = 1; break; }
            }
            if (!found) continue;
            skel = prj_find_name(a, bwd_type, g.skeleton_id);
            if (!skel || mech3d_load(a, skel, 0, &piece) != 0) continue;
            piece.origin[0] = nav.x; piece.origin[1] = nav.y; piece.origin[2] = nav.z;
            {
                /* leader at the start point; follower n at formation offset n-1 */
                int slot = per_table[g.table]++;
                float fx = 0, fz = 0, yaw, c = 0, sn = 0;
                formation f;
                void *grown_unused = NULL;
                {   /* the shell's chosen formations (-of= friendly / -oe= enemy) override the star's */
                    const char *ov = getenv(g.table == 0 ? "MW2_OF" : "MW2_OE");
                    find_formation(a, &m, ov && *ov ? ov : star[g.table][0] ? star[g.table] : "star", &f);
                    if (!f.found && ov && *ov) find_formation(a, &m, star[g.table][0] ? star[g.table] : "star", &f);
                }
                /* group heading = the start nav's heading; formation slots and facings are relative to it */
                yaw = nav.heading + (f.found ? f.leader_yaw : 0);
                if (slot > 0) {
                    float hx = cosf(nav.heading * 3.14159265f / 180.0f), hz = sinf(nav.heading * 3.14159265f / 180.0f), ox, oz;
                    if (f.found && slot - 1 < f.count) {
                        /* the follower's heading is the slot's yaw as it stands - NOT turned by the group heading
                         * (0x10009990 -> 0x10018dd0 -> 0x10018ec0: the slot's x / z go through the leader's matrix,
                         * 0x1002eb50, its yaw 0x101de940 straight into +0x60). DOSBox ORANSCN1: the Training Kitfox
                         * stands at heading 0 (the leader -100) and turns right for its goal at 108 */
                        ox = (float)f.x[slot - 1]; oz = (float)f.z[slot - 1]; yaw = f.yaw[slot - 1];
                    } else {
                        ox = (float)(((slot + 1) / 2) * 2000 * ((slot & 1) ? 1 : -1)); oz = 0; /* no table: side by side */
                    }
                    fx = hx * ox + hz * oz;      /* rotate the slot by the group heading (same convention as yaw) */
                    fz = -hz * ox + hx * oz;
                }
                {
                    world_actor *grown = realloc(*actors, (size_t)(*count + 1) * sizeof *grown), *ac;
                    (void)c; (void)sn; (void)grown_unused;
                    if (!grown) { mech3d_free(&piece); continue; }
                    *actors = grown;
                    ac = &(*actors)[(*count)++];
                    memset(ac, 0, sizeof *ac);
                    if (mw2_development_env("MW2_DEBUG_SPAWN")) fprintf(stderr, "spawn %s table %d slot %d formation %s (found %d, %d slots) start %s %d,%d off %.0f,%.0f %s\n", m.records[i].name, g.table, slot,
                                                            star[g.table][0] ? star[g.table] : "star", f.found, f.count, start_name, nav.x, nav.z, (double)fx, (double)fz, skel);   /* tests */
                    piece.origin[0] += (int32_t)lrintf(fx);
                    piece.origin[2] += (int32_t)lrintf(fz);
                    piece.heading = yaw;
                    ac->mech = piece;
                    ac->table = g.table;
                    ac->alliance = g.table >= 0 && g.table < 64 && nstar_set ? star_all[g.table] : 1;
                    ac->friendly = (m.records[i].external && strcasecmp(m.records[i].name, "USERSTAR") == 0) || (nstar_set && ac->alliance == 0);
                    ac->leader = slot == 0;
                    {   /* slot relative to the leader's facing, for the AI to hold while moving */
                        float lh = (nav.heading + (f.found ? f.leader_yaw : 0)) * 3.14159265f / 180.0f;
                        ac->form_x = cosf(lh) * fx - sinf(lh) * fz;
                        ac->form_z = sinf(lh) * fx + cosf(lh) * fz;
                        ac->form_yaw = yaw - (nav.heading + (f.found ? f.leader_yaw : 0));
                    }
                    snprintf(ac->group, sizeof ac->group, "%s", m.records[i].name);
                    snprintf(ac->skel, sizeof ac->skel, "%s", skel);
                    ac->ai_skill = g.skill;
                    ac->obj_class = m.records[i].chunks[k].size >= 26 ? (unsigned)(m.records[i].chunks[k].data[24] | m.records[i].chunks[k].data[25] << 8) : 6u;
                    /* GPS +0x1a: the unit object's flag word +0x14 (3Dfx 0x1003f3de -> 0x1003f3e5 keeps 0x400 / 0x800 / 0x1000 at
                     * every (re)spawn): 0x400 most units, 0x1000 some, 0x800 the dropship bomb turrets (TUR00DRP) - the player's
                     * targeting rules (GBL 0x2a... target test: +0x15 & 0x14, & 8, & 0x10; the GBL loader's copy ASSUMED) */
                    ac->unit_flags = m.records[i].chunks[k].size >= 28 ? (unsigned)(m.records[i].chunks[k].data[26] | m.records[i].chunks[k].data[27] << 8) : 0x400u;
                    ac->tex_offset = g.table >= 0 && g.table < 64 && star_tex[g.table] >= 0 && star_tex[g.table] < 16 ? star_tex[g.table] : 0;
                    {   /* and on its own parts: its levels of detail (glview actor_lod, ti_actor) copy it from them - left 0, a
                         * unit drawn by a lower level wore star 0's camouflage and crest in the ENHANCED / TITANIUM looks */
                        int q;
                        for (q = 0; q < ac->mech.part_count; q++) ac->mech.parts[q].tex_offset = ac->tex_offset;
                    }
                    ac->ai_level = g.pilot_level;
                    {   int q; for (q = 0; q < 3; q++) ac->ai_range[q] = (float)(g.ranges[q] ? g.ranges[q] : 250) * 100.0f; }
                    const char *loadout = prj_find_name(a, mek_type, g.mek_id);
                    snprintf(ac->loadout, sizeof ac->loadout, "%s", loadout ? loadout : g.loadout);
                    snprintf(ac->name, sizeof ac->name, "%s", g.name);
                    snprintf(ac->pilot, sizeof ac->pilot, "%s", g.pilot);
                    ac->have_anim = piece.anim_id && anim_load_id(a, piece.anim_id, &ac->anim) == 0 &&
                                    ac->anim.track_count >= 3;   /* vehicles/turrets: stub sets */
                    mech3d_pose(&ac->mech, NULL, 0);
                    ac->unit_class = ac->mech.unit_class;
                    {   /* top speed for every class from the MEK (engine 0x10041410: controller +0x88 = walk MP x 105.49,
                         * whatever the unit) - vehicles have no walk animation but drive at their MEK's speed */
                        char up[16];
                        size_t q;
                        for (q = 0; ac->loadout[q] && q < sizeof up - 1; q++) up[q] = (char)toupper((unsigned char)ac->loadout[q]);
                        up[q] = '\0';
                        mech3d_walk_rate(a, &ac->mech, ac->have_anim ? &ac->anim : NULL, up, &ac->speed, &ac->keys_per_s);
                    }
                }
            }
        }
    }
    bwd_mission_free(&m);
    return 0;
}

int world3d_spawns(prj_archive *a, const char *scene, mech3d *out)
{
    world_actor *ac;
    int n, i, k;
    if (world3d_actors(a, scene, &ac, &n) != 0) return -1;
    for (i = 0; i < n; i++) {
        mech3d_part *grown = realloc(out->parts, (size_t)(out->part_count + ac[i].mech.part_count) * sizeof *grown);
        if (!grown) break;
        out->parts = grown;
        for (k = 0; k < ac[i].mech.part_count; k++) out->parts[out->part_count++] = ac[i].mech.parts[k];
        free(ac[i].mech.parts);           /* models now owned by `out` */
        ac[i].mech.parts = NULL;
        ac[i].mech.part_count = 0;
    }
    free(ac);
    return n;
}

void world3d_free_actors(world_actor *actors, int count)
{
    int i;
    for (i = 0; i < count; i++) mech3d_free(&actors[i].mech);
    free(actors);
}

int world3d_compose(const world_actor *actors, int count, mech3d *out)
{
    int i, k, total = 0;
    memset(out, 0, sizeof *out);
    for (i = 0; i < count; i++) total += actors[i].mech.part_count;
    out->parts = malloc((size_t)(total ? total : 1) * sizeof *out->parts);
    if (!out->parts) return -1;
    for (i = 0; i < count; i++)
        for (k = 0; k < actors[i].mech.part_count; k++) {
            out->parts[out->part_count] = actors[i].mech.parts[k];
            out->parts[out->part_count++].tex_offset = actors[i].tex_offset;
        }
    return 0;
}

/* ---- posing ------------------------------------------------------------------ */

static void mat3_mul(float *o, const float *a, const float *b)
{
    float t[9];
    int r, c;
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++) t[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    memcpy(o, t, sizeof t);
}

static void mat3_axis(float *m, int axis, float deg)
{
    float c = cosf(deg * 3.14159265f / 180.0f), s = sinf(deg * 3.14159265f / 180.0f);
    static const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    memcpy(m, I, sizeof I);
    if (axis == 0) { m[4] = c; m[5] = -s; m[7] = s; m[8] = c; }
    else if (axis == 1) { m[0] = c; m[2] = s; m[6] = -s; m[8] = c; }
    else { m[0] = c; m[1] = -s; m[3] = s; m[4] = c; }
}

static void dos_matmul(int32_t out[9], const int32_t a[9], const int32_t b[9])
{
    int32_t product[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            product[i * 3 + j] = (int32_t)dos_r29((int64_t)a[i * 3] * b[j] +
                (int64_t)a[i * 3 + 1] * b[3 + j] + (int64_t)a[i * 3 + 2] * b[6 + j]);
    memcpy(out, product, sizeof product);
}

/* The torso controller (GBL 0x27a96) passes mode 1 to 0x3bfb2.
 * When both angles are nonzero it derives column 1 from columns 2 and 0. */
static void dos_torso_rotation(int32_t pitch, int32_t yaw, int32_t rot[9])
{
    dos_rotation(pitch, yaw, 0, rot);
    if (pitch == 0 || yaw == 0) return;
    const int64_t cp = dos_cos(pitch), sp = dos_sin(pitch);
    const int64_t cy = dos_cos(yaw), sy = dos_sin(yaw);
    rot[0] = (int32_t)cy;
    rot[2] = (int32_t)sy;
    rot[3] = (int32_t)dos_r29(sp * sy);
    rot[5] = (int32_t)-dos_r29(sp * cy);
    rot[6] = (int32_t)-dos_r29(cp * sy);
    rot[8] = (int32_t)dos_r29(cp * cy);
    rot[1] = (int32_t)dos_r29((int64_t)rot[5] * rot[6] - (int64_t)rot[3] * rot[8]);
    rot[4] = (int32_t)dos_r29((int64_t)rot[8] * rot[0] - (int64_t)rot[2] * rot[6]);
    rot[7] = (int32_t)dos_r29((int64_t)rot[2] * rot[3] - (int64_t)rot[0] * rot[5]);
}

static void dos_normalize(int32_t matrix[9]);

static int dos_rotation_slot(const mech3d *m, const anim_set *anim, int node)
{
    for (int k = 0; k < m->bind_count; k++) {
        const int track = m->bind_track[k];
        if (m->bind_node[k] == node && track >= 0 && track < anim->track_count &&
            anim->tracks[track].type >= 3 && anim->tracks[track].type <= 5)
            return k;
    }
    return -1;
}

/* GBL 0x1e390 adds an axis rotation to each joint's existing Q29 matrix.
 * The scheduler runs the most recently attached track first. */
void mech3d_dos_anim_apply(const mech3d *m, const anim_set *anim, anim_player *player)
{
    if (!player->dos_applied) return;
    for (int k = m->bind_count - 1; k >= 0; k--) {
        const int track = m->bind_track[k], node = m->bind_node[k];
        if (track < 0 || track >= anim->track_count || node == m->twist_node || node == m->pitch_node)
            continue;
        const int type = anim->tracks[track].type;
        if (type < 3 || type > 5) continue;
        const int slot = dos_rotation_slot(m, anim, node);
        int32_t *matrix = player->dos_rot[slot], rotation[9];
        unsigned *left = &player->dos_rot_left[slot];
        if (!*left) {
            dos_rotation(0, 0, 0, matrix);
            *left = 128;
        }
        const int32_t step = player->dos_step[track];
        dos_rotation(type == 3 ? step : 0, type == 4 ? step : 0, type == 5 ? step : 0, rotation);
        dos_matmul(matrix, matrix, rotation);
        /* DOS staggers normalization between objects. Use its mean interval. */
        if (--*left == 0) {
            dos_normalize(matrix);
            *left = 128;
        }
    }
}

static void solve_nodes(const mech3d *m, const anim_set *anim, float t,
                        float wrot[MECH3D_MAX_NODES][9], float wpos[MECH3D_MAX_NODES][3],
                        int done[MECH3D_MAX_NODES], int32_t eye_xz[2])
{
    float hr[9];
    int32_t dos_root[9], dos_world[MECH3D_MAX_NODES][9];
    int i, k, pass;
    static const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const int dos_hips = mech3d_dos_hips && m->bind_count > 0 && m->centre_h > 0;   /* an animated unit (a mech) */

    if (dos_hips) dos_rotation(0, (int32_t)lrintf(m->heading * 65536.0f), 0, dos_root);
    else mat3_axis(hr, 1, m->heading);
    memset(done, 0, MECH3D_MAX_NODES * sizeof *done);
    /* resolve parents first: repeat until every node is placed (tree depth is small) */
    for (pass = 0; pass < MECH3D_MAX_NODES; pass++) {
        int progress = 0;
        for (i = 0; i < m->skel_count; i++) {
            float lrot[9], lpos[3], tmp[9];
            int32_t dos_local[9];
            int pi = -1;
            if (done[i]) continue;
            if (m->skel_parent[i] >= 0 && m->skel_parent[i] != m->skel_index[i]) {
                for (k = 0; k < m->skel_count; k++) if (m->skel_index[k] == m->skel_parent[i]) pi = k;
                if (pi >= 0 && !done[pi]) continue;
            }
            const int torso = m->twist_node >= 0 && m->skel_index[i] == m->twist_node;
            const int weapon = m->pitch_node >= 0 && m->skel_index[i] == m->pitch_node;
            for (k = 0; k < 3; k++) lpos[k] = (float)m->skel_offset[i][k];
            if (dos_hips && pi >= 0 && (m->skel_parent[pi] < 0 || m->skel_parent[pi] == m->skel_index[pi]))
                lpos[0] = lpos[1] = lpos[2] = 0;
            if (dos_hips) {
                dos_torso_rotation(torso ? (int32_t)lrintf(-m->tilt * 65536.0f) : 0,
                                   torso ? (int32_t)lrintf(m->twist * 65536.0f) : 0, dos_local);
                if (weapon && m->gun_pitch != 0) {
                    int32_t gun[9];
                    dos_rotation((int32_t)lrintf(-m->gun_pitch * 65536.0f), 0, 0, gun);
                    dos_matmul(dos_local, dos_local, gun);
                }
            } else {
                memcpy(lrot, I, sizeof I);
                if (torso && m->tilt != 0) {
                    mat3_axis(tmp, 0, -m->tilt);
                    mat3_mul(lrot, lrot, tmp);
                }
                if (torso && m->twist != 0) {
                    mat3_axis(tmp, 1, m->twist);
                    mat3_mul(lrot, lrot, tmp);
                }
                if (weapon && m->gun_pitch != 0) {
                    mat3_axis(tmp, 0, -m->gun_pitch);
                    mat3_mul(lrot, lrot, tmp);
                }
            }
            if (anim) {
                int used_joint_rotation = 0;
                for (k = 0; k < m->bind_count; k++) {
                    int tr = m->bind_track[k];
                    if (m->bind_node[k] != m->skel_index[i] || tr < 0 || tr >= anim->track_count) continue;
                    const int type = anim->tracks[tr].type;
                    /* The DOS controller replaces the torso and gun rotations while their translations persist. */
                    if (type > 2 && (torso || (dos_hips && m->pose_dos && weapon) || used_joint_rotation)) continue;
                    const float v = m->pose_dos ? (float)m->pose_dos->dos_value[tr] / (type > 2 ? 65536.0f : 1.0f) :
                                    anim_value(anim, tr, t) + (m->pose_off ? m->pose_off[tr] : 0.0f);
                    if (type >= 0 && type <= 2) lpos[type] += v;
                    else if (type >= 3 && type <= 5) {
                        if (dos_hips) {
                            if (m->pose_dos && m->pose_dos->dos_rot_left[k]) {
                                memcpy(dos_local, m->pose_dos->dos_rot[k], sizeof dos_local);
                                used_joint_rotation = 1;
                                continue;
                            }
                            const int32_t angle = m->pose_dos ? m->pose_dos->dos_value[tr] : (int32_t)lrintf(v * 65536.0f);
                            int32_t delta[9];
                            dos_rotation(type == 3 ? angle : 0, type == 4 ? angle : 0, type == 5 ? angle : 0, delta);
                            dos_matmul(dos_local, dos_local, delta);
                        } else {
                            mat3_axis(tmp, type - 3, v);
                            mat3_mul(lrot, lrot, tmp);
                        }
                    }
                }
            }
            if (dos_hips) {
                const int32_t *parent = pi < 0 ? dos_root : dos_world[pi];
                dos_matmul(dos_world[i], parent, dos_local);
                for (k = 0; k < 9; k++) wrot[i][k] = (float)dos_world[i][k] / 536870912.0f;
                if (eye_xz && m->skel_index[i] == m->eye_node) {
                    eye_xz[0] = dos_world[i][2];
                    eye_xz[1] = dos_world[i][8];
                }
                for (k = 0; k < 3; k++) {
                    double offset = (double)parent[k * 3] * lpos[0] +
                                    (double)parent[k * 3 + 1] * lpos[1] +
                                    (double)parent[k * 3 + 2] * lpos[2];
                    wpos[i][k] = (pi < 0 ? (float)m->origin[k] : wpos[pi][k]) +
                                 (float)floor(offset / 536870912.0 + 0.5);
                }
                /* These units already store the centre in their model origin. */
                if (pi < 0 && m->unit_class != 2 && m->unit_class != 3 && m->unit_class != 5 && m->unit_class != 8)
                    wpos[i][1] += (float)m->centre_h;
            } else {
                const float *parent = pi < 0 ? hr : wrot[pi];
                mat3_mul(wrot[i], parent, lrot);
                for (k = 0; k < 3; k++)
                    wpos[i][k] = parent[k * 3] * lpos[0] + parent[k * 3 + 1] * lpos[1] + parent[k * 3 + 2] * lpos[2] +
                                 (pi < 0 ? (float)m->origin[k] : wpos[pi][k]);
            }
            done[i] = 1;
            progress = 1;
        }
        if (!progress) break;
    }
}

static void mounts_local(mech3d *m)
{
    mech3d tmp = *m;
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3];
    int done[MECH3D_MAX_NODES], k, q;
    tmp.origin[0] = tmp.origin[1] = tmp.origin[2] = 0;
    tmp.heading = 0; tmp.twist = 0; tmp.tilt = 0; tmp.gun_pitch = 0;
    solve_nodes(&tmp, NULL, 0, wrot, wpos, done, NULL);
    m->mount_local_ok = 0;
    for (k = 0; k < m->skel_count; k++)
        for (q = 0; q < 8; q++)
            if (m->pofo_node[q] >= 0 && m->skel_index[k] == m->pofo_node[q] && done[k]) {
                memcpy(m->mount_local[q], wpos[k], sizeof m->mount_local[q]);
                m->mount_local_ok |= 1u << q;
            }
}
int mech3d_group_point(const mech3d *m, int group, const float origin[3], float heading, float out[3])
{
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3], c, sn, ctr[3] = {0, 0, 0}, lw[3];
    int done[MECH3D_MAX_NODES], i, k, g, node = -1, part = -1;
    mech3d tmp = *m;
    for (g = group; g >= 0 && node < 0; g = g == 3 ? -1 : 3)   /* 0x1000fec0(group), else 0x1000fec0(3) */
        for (i = 0; i < m->part_count && node < 0; i++) if (m->parts[i].group == g && m->parts[i].node >= 0) { node = m->parts[i].node; part = i; }
    if (node < 0) return -1;
    {   /* the node's object (0x1000f760: node +0x6c) gives its world bounding centre (0x10029890: object +0x34..+0x3c) - the
         * local centre +0x28..+0x30 (the vertices' box middle, x 0.5, 0x100290c0) through the node's placement (0x10029c10) */
        const mech3d_part *p = &m->parts[part];
        if (p->model.object_count > 0 && p->model.objects[0].vert_count > 0) {
            const wtb_object *o = &p->model.objects[0];
            float mn[3], mx[3];
            int v, j;
            for (j = 0; j < 3; j++) { mn[j] = 1e30f; mx[j] = -1e30f; }
            for (v = 0; v < o->vert_count; v++) {
                float q[3] = {(float)o->verts[v].x, (float)o->verts[v].y, (float)o->verts[v].z};
                for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
            }
            for (j = 0; j < 3; j++) ctr[j] = (mn[j] + mx[j]) * 0.5f;
        }
    }
    tmp.origin[0] = tmp.origin[1] = tmp.origin[2] = 0;
    tmp.heading = 0;
    solve_nodes(&tmp, (const anim_set *)m->pose_anim, m->pose_t, wrot, wpos, done, NULL);
    for (k = 0; k < m->skel_count; k++) {
        const float *l = lw, *R = wrot[k];
        if (m->skel_index[k] != node || !done[k]) continue;
        for (i = 0; i < 3; i++) lw[i] = wpos[k][i] + R[i * 3] * ctr[0] + R[i * 3 + 1] * ctr[1] + R[i * 3 + 2] * ctr[2];
        c = cosf(heading * 3.14159265f / 180.0f); sn = sinf(heading * 3.14159265f / 180.0f);
        out[0] = origin[0] + c * l[0] + sn * l[2];   /* mat3_axis about y: x' = c x + s z, z' = -s x + c z */
        out[1] = origin[1] + l[1];
        out[2] = origin[2] - sn * l[0] + c * l[2];
        return 0;
    }
    return -1;
}
int mech3d_mount_world(const mech3d *m, int slot, const float origin[3], float heading, float out[3])
{
    float c, sn;
    const float *l;
    if (slot < 0 || slot > 7) return -1;
    if (m->mount_ok & (1u << slot)) {   /* posed: animation and twist as drawn */
        out[0] = origin[0] + m->mount_pos[slot][0] - m->mount_from[0];
        out[1] = origin[1] + m->mount_pos[slot][1] - m->mount_from[1];
        out[2] = origin[2] + m->mount_pos[slot][2] - m->mount_from[2];
        return 0;
    }
    if (!(m->mount_local_ok & (1u << slot))) return -1;
    l = m->mount_local[slot];
    c = cosf(heading * 3.14159265f / 180.0f); sn = sinf(heading * 3.14159265f / 180.0f);
    /* the skeleton's yaw convention (mat3_axis about y): x' = c x + s z, z' = -s x + c z */
    out[0] = origin[0] + c * l[0] + sn * l[2];
    out[1] = origin[1] + l[1];
    out[2] = origin[2] - sn * l[0] + c * l[2];
    return 0;
}

void mech3d_mount_rot(const mech3d *m, int slot, float heading, float rot[9])
{
    float c = cosf(heading * 3.14159265f / 180.0f), sn = sinf(heading * 3.14159265f / 180.0f);
    if (slot >= 0 && slot < 8 && (m->mount_ok & (1u << slot))) { memcpy(rot, m->mount_rot[slot], 9 * sizeof *rot); return; }
    rot[0] = c;   rot[1] = 0; rot[2] = sn;   /* mat3_axis about y */
    rot[3] = 0;   rot[4] = 1; rot[5] = 0;
    rot[6] = -sn; rot[7] = 0; rot[8] = c;
}

void mech3d_pose(mech3d *m, const anim_set *anim, float t)
{
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3];
    int done[MECH3D_MAX_NODES], i, k;
    m->eye_dos_xz[0] = m->eye_dos_xz[1] = 0;
    solve_nodes(m, anim, t, wrot, wpos, done, m->eye_dos_xz);
    m->pose_anim = anim; m->pose_t = t;
    m->eye_ok = 0;
    m->gun_pivot_ok = 0;
    m->mount_ok = 0;
    m->mount_from[0] = (float)m->origin[0]; m->mount_from[1] = (float)m->origin[1]; m->mount_from[2] = (float)m->origin[2];
    for (k = 0; k < m->skel_count; k++) {
        int q;
        if (m->eye_node >= 0 && m->skel_index[k] == m->eye_node && done[k]) {
            memcpy(m->eye_pos, wpos[k], sizeof m->eye_pos);
            memcpy(m->eye_rot, wrot[k], sizeof m->eye_rot);
            m->eye_ok = 1;
        }
        if (m->pitch_node >= 0 && m->skel_index[k] == m->pitch_node && done[k]) {
            memcpy(m->gun_pivot, wpos[k], sizeof m->gun_pivot);
            m->gun_pivot_ok = 1;
        }
        for (q = 0; q < 8; q++)
            if (m->pofo_node[q] >= 0 && m->skel_index[k] == m->pofo_node[q] && done[k]) {
                memcpy(m->mount_pos[q], wpos[k], sizeof m->mount_pos[q]);
                memcpy(m->mount_rot[q], wrot[k], sizeof m->mount_rot[q]);
                m->mount_ok |= 1u << q;
            }
    }
    for (i = 0; i < m->part_count; i++) {
        mech3d_part *p = &m->parts[i];
        for (k = 0; k < m->skel_count; k++)
            if (m->skel_index[k] == p->node && done[k]) {
                p->pos[0] = (int32_t)lrintf(wpos[k][0]);
                p->pos[1] = (int32_t)lrintf(wpos[k][1]);
                p->pos[2] = (int32_t)lrintf(wpos[k][2]);
                memcpy(p->rot, wrot[k], sizeof p->rot);
                p->has_rot = 1;
                break;
            }
    }
}

float mech3d_stride(const mech3d *m, const anim_set *anim, int first, int count)
{
    /* body travel per key = backward motion of the planted (lowest) foot */
    mech3d tmp = *m;
    float wrot[MECH3D_MAX_NODES][9], a[MECH3D_MAX_NODES][3], b[MECH3D_MAX_NODES][3], total = 0;
    int da[MECH3D_MAX_NODES], db[MECH3D_MAX_NODES], k, i, keys = 0;
    tmp.origin[0] = tmp.origin[1] = tmp.origin[2] = 0;
    tmp.heading = 0;
    for (k = first; k < first + count; k++) {
        int low = -1;
        solve_nodes(&tmp, anim, (float)k, wrot, a, da, NULL);
        solve_nodes(&tmp, anim, (float)k + 1.0f, wrot, b, db, NULL);
        for (i = 0; i < tmp.skel_count; i++) {
            int bound = 0, j;
            for (j = 0; j < tmp.bind_count; j++) if (tmp.bind_node[j] == tmp.skel_index[i]) bound = 1;
            if (!bound || !da[i] || !db[i]) continue;
            if (low < 0 || a[i][1] + b[i][1] < a[low][1] + b[low][1]) low = i;
        }
        if (low < 0) continue;
        total += -(b[low][2] - a[low][2]);   /* forward is +z */
        keys++;
    }
    return keys ? total / (float)keys : 0;
}

int mech3d_walk_rate(prj_archive *a, const mech3d *m, const anim_set *anim, const char *loadout,
                     float *speed, float *keys_per_s)
{
    mek_def md;
    int first = 0, count = 12;
    float stride;
    *speed = 0;
    *keys_per_s = 6.0f;
    if (mek_load(a, loadout, &md, MEK_LOOSE_OR_ARCHIVE) != 0) return -1;
    /* full throttle = walk MP x 105.4945 / 64 cm per tick at 182 ticks/s = walk MP x 300 cm/s (engine 0x10041410 /
     * 0x1001a180). The cockpit's "NN kph" (0x10018470) prints |v| x 6.516 x 1.5 - half as much again as the true
     * speed - which is why DOS reads 160 kph for the 10-MP training mech (10 x 300 cm/s x 1.5 = 162) and 75 for the
     * Timber Wolf while it still closes the last 7 % to 80. The port had calibrated the true speed to the readout
     * (floor(1.5 x walk) x 300), a mech 1.4 - 1.5 x too fast. */
    *speed = (float)md.walk_mp * 300.0f;
    if (!anim || anim_sequence(anim, 0, &first, &count) != 0) return -1;
    stride = mech3d_stride(m, anim, first, count);
    if (stride > 1.0f && *speed > 0) *keys_per_s = *speed / stride;
    return 0;
}

int mech3d_default_loadout(prj_archive *a, const char *record, char *out, size_t outlen)
{
    /* MTAB entries hold NUL-separated short id, prefix, record name, display name */
    prj_record mt;
    char lower[16];
    size_t i, o;
    for (i = 0; record[i] && i < sizeof lower - 1; i++) lower[i] = (char)tolower((unsigned char)record[i]);
    lower[i] = '\0';
    if (prj_read_named(a, "MTAB", "MECH", &mt) != PRJ_OK) return -1;
    for (o = 2; o + i < mt.size; o++) {
        size_t p;
        if (mt.data[o - 1] != 0 || strcmp((const char *)mt.data + o, lower) != 0) continue;
        p = o - 1;
        while (p > 0 && mt.data[p - 1]) p--;              /* start of the preceding string (prefix) */
        snprintf(out, outlen, "%s00STD", (const char *)mt.data + p);
        for (i = 0; out[i]; i++) out[i] = (char)toupper((unsigned char)out[i]);
        prj_record_free(&mt);
        return 0;
    }
    prj_record_free(&mt);
    return -1;
}

void mech3d_hit_weights(const mech3d *m, float w[8])
{
    int i, k;
    for (i = 0; i < 8; i++) w[i] = 0;
    for (i = 0; i < m->part_count; i++) {
        const mech3d_part *p = &m->parts[i];
        const wtb_object *o;
        float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f};
        if (p->group < 1 || p->group > 8 || p->model.object_count < 1) continue;
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            float x = (float)o->verts[k].x, y = (float)o->verts[k].y;
            if (x < mn[0]) mn[0] = x;
            if (x > mx[0]) mx[0] = x;
            if (y < mn[1]) mn[1] = y;
            if (y > mx[1]) mx[1] = y;
        }
        if (o->vert_count) w[p->group - 1] += (mx[0] - mn[0]) * (mx[1] - mn[1]);
    }
}

int mech3d_head_point(const mech3d *m, float out[3])
{
    int i, k, n = 0;
    if (m->eye_ok) { memcpy(out, m->eye_pos, sizeof m->eye_pos); return 0; }
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (i = 0; i < m->part_count; i++) {
        const mech3d_part *p = &m->parts[i];
        const wtb_object *o;
        if (p->group != 1 || p->model.object_count < 1) continue;
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            const wtb_vertex *v = &o->verts[k];
            float w[3], a;
            if (p->has_rot) {
                const float *R = p->rot;
                w[0] = R[0] * (float)v->x + R[1] * (float)v->y + R[2] * (float)v->z + (float)p->pos[0];
                w[1] = R[3] * (float)v->x + R[4] * (float)v->y + R[5] * (float)v->z + (float)p->pos[1];
                w[2] = R[6] * (float)v->x + R[7] * (float)v->y + R[8] * (float)v->z + (float)p->pos[2];
            } else {
                a = p->yaw * 3.14159265f / 180.0f;
                w[0] = cosf(a) * (float)v->x + sinf(a) * (float)v->z + (float)p->pos[0];
                w[1] = (float)v->y + (float)p->pos[1];
                w[2] = -sinf(a) * (float)v->x + cosf(a) * (float)v->z + (float)p->pos[2];
            }
            for (n = 0; n < 3; n++) { if (w[n] < lo[n]) lo[n] = w[n]; if (w[n] > hi[n]) hi[n] = w[n]; }
            n = 1;
        }
    }
    if (lo[0] > hi[0]) return -1;
    for (k = 0; k < 3; k++) out[k] = 0.5f * (lo[k] + hi[k]);
    return 0;
}

/* world point -> the part's model space */
static void to_local(const mech3d_part *p, const float w[3], float l[3])
{
    float q[3] = {w[0] - (float)p->pos[0], w[1] - (float)p->pos[1], w[2] - (float)p->pos[2]};
    if (p->has_rot) {
        const float *R = p->rot;   /* local = R^T q */
        l[0] = R[0] * q[0] + R[3] * q[1] + R[6] * q[2];
        l[1] = R[1] * q[0] + R[4] * q[1] + R[7] * q[2];
        l[2] = R[2] * q[0] + R[5] * q[1] + R[8] * q[2];
    } else {
        float a = p->yaw * 3.14159265f / 180.0f, c = cosf(a), sn = sinf(a);
        l[0] = c * q[0] - sn * q[2];
        l[1] = q[1];
        l[2] = sn * q[0] + c * q[2];
    }
}

/* the piece's bounding sphere in model space (0x10029060, at load): the centre is the middle of its vertex box (object
 * +0x28, placed by 0x10029c10), the radius (+0x40) the farthest vertex from it - as msim's piece_sphere for the probes */
static void build_sphere(mech3d_part *p)
{
    const wtb_object *o;
    float mn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, mx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, c[3], r2 = 0;
    int k, j;
    p->sphere_ok = 1;
    p->hull_radius = 0;
    if (p->model.object_count < 1) return;
    o = &p->model.objects[0];
    if (o->vert_count < 1) return;
    for (k = 0; k < o->vert_count; k++) {
        const float v[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
        for (j = 0; j < 3; j++) { if (v[j] < mn[j]) mn[j] = v[j]; if (v[j] > mx[j]) mx[j] = v[j]; }
    }
    for (j = 0; j < 3; j++) c[j] = (mn[j] + mx[j]) * 0.5f;
    for (k = 0; k < o->vert_count; k++) {
        float dx = (float)o->verts[k].x - c[0], dy = (float)o->verts[k].y - c[1], dz = (float)o->verts[k].z - c[2];
        if (dx * dx + dy * dy + dz * dz > r2) r2 = dx * dx + dy * dy + dz * dz;
    }
    memcpy(p->hull_center, c, sizeof c);
    p->hull_radius = sqrtf(r2);
}

/* GBL 0x389f0: round the box midpoint down, then truncate the radius from
 * that integer centre to its farthest vertex. */
void mech3d_dos_model_sphere(const wtb_object *o, int32_t sphere[4])
{
    memset(sphere, 0, 4 * sizeof *sphere);
    if (o->vert_count <= 0) return;
    int32_t low[3] = {o->verts[0].x, o->verts[0].y, o->verts[0].z};
    int32_t high[3] = {low[0], low[1], low[2]};
    for (int i = 1; i < o->vert_count; i++) {
        const int32_t v[3] = {o->verts[i].x, o->verts[i].y, o->verts[i].z};
        for (int j = 0; j < 3; j++) {
            if (v[j] < low[j]) low[j] = v[j];
            if (v[j] > high[j]) high[j] = v[j];
        }
    }
    for (int j = 0; j < 3; j++) sphere[j] = (int32_t)(((int64_t)low[j] + high[j]) >> 1);
    double radius2 = 0.0;
    for (int i = 0; i < o->vert_count; i++) {
        const double dx = (double)o->verts[i].x - sphere[0];
        const double dy = (double)o->verts[i].y - sphere[1];
        const double dz = (double)o->verts[i].z - sphere[2];
        const double distance2 = dx * dx + dy * dy + dz * dz;
        if (distance2 > radius2) radius2 = distance2;
    }
    sphere[3] = (int32_t)sqrt(radius2);
}

/* Engine 0x100103e0 over a unit's pieces: each piece is a type 6 object (0x10026430 -> 0x1000ffd0(6)), which has no
 * test of its own in 0x1024b3a8, so 0x10010650 -> 0x100107b0 takes the bounding sphere's entry (0x10029db0) as the
 * hit: the projection on the segment less the radius; a start inside the sphere hits at 10 cm, an entry before the
 * start (0) leaves the whole segment; past the segment's end, a miss. The nearest piece wins (strictly nearer: the
 * first in the list keeps a tie). The piece's location is its object +0x16 (0x10026430 -> 0x10029840, from the OBJL
 * chunk 0x1003ecb1; 0 for a piece without one), which 0x10044f60 passes to the damage (0x100171d0). */
int mech3d_hull_hit(mech3d *m, const float o[3], const float d[3], unsigned gone_mask, float *t, int *loc)
{
    float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), best = 3.4e38f;
    int i, hit = 0;
    if (!(len > 0.0f)) return 0;
    for (i = 0; i < m->part_count; i++) {
        mech3d_part *p = &m->parts[i];
        float l0[3], v[3], c2, b, tp, e, hl, r;
        if (p->hidden || !p->objl || p->model.object_count < 1 || mech3d_fly_loc(m, i, gone_mask)) continue;   /* blown off: out of
                                                                                                    * the list (0x10015be0) */
        if (!p->sphere_ok) build_sphere(p);
        r = p->hull_radius;
        if (!(r >= 1e-7f)) continue;                     /* 0x10029db0: no radius, no entry */
        to_local(p, o, l0);
        v[0] = p->hull_center[0] - l0[0]; v[1] = p->hull_center[1] - l0[1]; v[2] = p->hull_center[2] - l0[2];
        c2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - r * r;
        if (c2 < 0) e = 10.0f;                           /* the start inside: 10 cm (0x10247700) */
        else {
            float ld[3], w[3] = {o[0] + d[0], o[1] + d[1], o[2] + d[2]};
            to_local(p, w, ld);
            b = v[0] * (ld[0] - l0[0]) + v[1] * (ld[1] - l0[1]) + v[2] * (ld[2] - l0[2]);
            if (b < 0) continue;                         /* behind the start */
            tp = b / len;
            if (tp * tp - c2 < 0) continue;              /* passes outside */
            e = tp - r;
            if (e < 0) e = 0;
            else if (len <= e) continue;                 /* entered past the end */
        }
        hl = e > 0 ? e : len;                            /* 0x100107b0: the segment ends at the entry */
        if (!(e < best) || !(hl < best)) continue;
        best = hl; hit = 1;
        *loc = p->group;
    }
    if (hit) *t = best < len ? best / len : 1.0f;
    return hit;
}

/* ---- path tasks (TSK type 5 over PTBL paths): see mech3d.h -------------------------------------------------- */

#define WP_NODES (MAX_NODES * 4)
#define WP_TAU 54      /* GBL 0x4a990: truncate 0.3 seconds to 54 ticks. */
typedef struct { int32_t R[9]; float t[3]; } wp_xf;   /* DOS 2.29 rotation and centimetres */
typedef struct { int32_t last, cur; } wp_filt;
typedef struct {
    char     rec[11];
    int16_t  parent[WP_NODES];
    uint8_t  present[WP_NODES], dyn[WP_NODES], over[WP_NODES];
    uint8_t  rotations[WP_NODES];
    uint8_t  anim[WP_NODES];      /* turned / moved in place by a spin (type 0) or circling (type 2) task: carries its subtree */
    wp_xf    local[WP_NODES];     /* the node's local transform: its OBJ placement (yaw, as world3d_append), or its path's */
    wp_xf    over_xf[WP_NODES];   /* a destroyed variant put in its intact object's place: this world transform */
    wp_xf    place;               /* the record's placement in the world (BLKX), recovered from a placed part */
} wp_rec;
typedef struct {
    int      type;                /* TSK type: 5 path, 0 spin, 1 colour frames, 2 circling, 4 sound */
    int      rec, node, mode, rotate, ended;   /* mode 0 loop, 1 repeat, 2 oneshot */
    uint32_t period;
    int64_t  due;
    int32_t  start;
    int      path;
    wp_filt  pos[3], ang[3];      /* x y z; pitch yaw roll */
    int32_t  spin[3], spin_period;   /* 16.16 degrees per spin_period ticks */
    int32_t  last;               /* type 0 and 2: last update tick */
    int32_t  circle_turn, circle_speed, circle_angle;   /* 16.16 degrees/s, cm/s and degrees */
    uint16_t frames[16];          /* type 1: the colour words (index << 4) */
    int      nframes, *cparts, ncparts;   /* type 1: the frame count; the world parts of the node's model */
    int      range;               /* type 4: audible range, cm */
    char     snd[24];             /* type 4: the sound's SNDTABLE name */
    int      runs;                /* type 4: runs so far (the caller acts once per run) */
    float    sound_pos[3];        /* pose before this frame's circling or path tasks */
    int      sound_pos_ok;
} wp_task;
struct world3d_paths {
    wp_rec   *recs;
    int       nrec;
    bwd_path *paths;              /* the mission's path table in load order (0x101e8e20: 64 at most) */
    int       npath;
    wp_task  *tasks;
    int       ntask;
    int      *part_rec, *part_node;   /* per world part: the record / OBJ node it hangs on when carried, -1 */
    int       nparts;
};

static void wp_yaw(wp_xf *x, float deg)
{
    dos_rotation(0, (int32_t)lrintf(deg * 65536.0f), 0, x->R);
}

static void wp_mul(const wp_xf *a, const wp_xf *b, wp_xf *o)
{
    wp_xf r;
    dos_matmul(r.R, a->R, b->R);
    for (int i = 0; i < 3; i++) {
        const double translation = (double)a->R[i * 3] * b->t[0] + (double)a->R[i * 3 + 1] * b->t[1] +
                                   (double)a->R[i * 3 + 2] * b->t[2];
        r.t[i] = a->t[i] + (float)floor(translation / (1 << 29) + 0.5);
    }
    *o = r;
}

/* a root: no parent - or a parent with OBJ parent -2, which the engine bakes into the world geometry with the block
 * matrix and gives no scene node (GBL DOS 0x36ea0: parent -2 -> 0x3be55 / 0x3ae05, node slot 0x113830 = 0), so its
 * children are made with parent node 0 (0x51410 <- 0x113830[parent] = 0) and stand at the scene's top level: a path on
 * such a child is in world coordinates like a root's (BRANSCN1 BRANARE2 OBJ 8 "lift", child of OBJ 0: the platform the
 * player starts on rises 142251 -> 144151 - DOSBox T_bran_04..10, and with point 1 patched 100 m higher the player rides
 * it 100 m up, T_branA_*) */
static int wp_root(const wp_rec *r, int i)
{
    int p = r->parent[i];
    return p < 0 || p >= WP_NODES || p == i || !r->present[p] || r->parent[p] == -2;
}

static int wp_world(const wp_rec *r, int i, wp_xf *out, int depth)
{
    wp_xf p;
    if (i < 0 || i >= WP_NODES || !r->present[i] || depth > 64) return -1;
    if (r->over[i]) { *out = r->over_xf[i]; return 0; }
    /* a root's local matrix is block matrix x OBJ (0x10025450: 0x101dd738[block] -> 0x1002ef10 -> 0x1000f880); a path
     * replaces it, so a root's path is in world coordinates (CYANARE1's monorail: OBJ + BLKX = its path's point 0) */
    if (wp_root(r, i)) { if (r->dyn[i]) *out = r->local[i]; else wp_mul(&r->place, &r->local[i], out); return 0; }
    if (wp_world(r, r->parent[i], &p, depth + 1) != 0) return -1;
    wp_mul(&p, &r->local[i], out);
    return 0;
}

static int wp_under(const wp_rec *r, int i, int anc)   /* i is anc or below it */
{
    int d;
    for (d = 0; d < 64 && i >= 0 && i < WP_NODES && r->present[i]; d++) {
        if (i == anc) return 1;
        if (wp_root(r, i)) break;
        i = r->parent[i];
    }
    return 0;
}

static int wp_carried(const wp_rec *r, int i)   /* a path (or spin / circling) node at or above i */
{
    int d;
    for (d = 0; d < 64 && i >= 0 && i < WP_NODES && r->present[i]; d++) {
        if (r->dyn[i] || r->anim[i]) return 1;
        if (wp_root(r, i)) break;
        i = r->parent[i];
    }
    return 0;
}

static void wp_reset(wp_task *t, const bwd_path *ph, int32_t now)
{
    int k;
    for (k = 0; k < 3; k++) {
        t->pos[k].last = t->ang[k].last = now;
        t->pos[k].cur = ph->pt[0].p[k];
        t->ang[k].cur = 0;
    }
}

static int32_t wp_filter(wp_filt *f, int32_t target, int32_t now)
{
    f->cur = dos_servo_step(f->cur, target, WP_TAU, now - f->last);
    f->last = now;
    return f->cur;
}

/* Shift the current angle to the nearest equivalent value before stepping (GBL 0x1c1d7). */
static int32_t wp_angle(wp_filt *f, int32_t target, int32_t now)
{
    const int32_t turn = 360 * 65536;
    int32_t delta = (int32_t)((uint32_t)target - (uint32_t)f->cur) % turn;
    if (delta > turn / 2) delta -= turn;
    if (delta < -turn / 2) delta += turn;
    f->cur = (int32_t)((uint32_t)target - (uint32_t)delta);
    f->cur = wp_filter(f, target, now) % turn;
    return f->cur;
}

/* 0x10030120: the heading of (dx, dz), degrees from +z towards +x, from the engine's arctangent table (0x1002ffb0 fills
 * 0x1015e6f0[i] = atan(i / 512) in degrees, i = 0..511, [512] = 45): the smaller of |dx|, |dz| over the larger, x 512 +
 * 0.5, truncated, is the index - |dx| < |dz|: table; else 90 - table; |dz| negative: 180 - that; dx negative: negated.
 * Both under 1e-7: 45; dx alone: 0 / 180 by dz's sign; dz alone: 90 / -90 by dx's; |dx| = |dz| (within 1e-7): 45.
 * Steps of 1/512 in the ratio: within 0.056 degrees of atan2 */
static float wp_heading(float dx, float dz)
{
    static float tab[513];
    float ax = fabsf(dx), az = fabsf(dz), r;
    if (tab[512] == 0.0f) {
        int i;
        for (i = 0; i < 512; i++) tab[i] = (float)(atan((double)i * 0.001953125) * 57.29577957855229);
        tab[512] = 45.0f;
    }
    if (ax < 1e-7f) return az < 1e-7f ? 45.0f : dz < 0 ? 180.0f : 0.0f;
    if (az < 1e-7f) return dx < 0 ? -90.0f : 90.0f;
    if (fabsf(ax - az) < 1e-7f) r = 45.0f;
    else if (ax < az) r = tab[(int)(ax / az * 512.0f + 0.5f)];
    else r = 90.0f - tab[(int)(az / ax * 512.0f + 0.5f)];
    if (dz < 0) r = 180.0f - r;
    if (dx < 0) r = -r;
    return r;
}
float mech3d_heading(float dx, float dz) { return wp_heading(dx, dz); }

/* One run of the path task (GBL 0x1bf29). A zero return ends the task. */
static int wp_run(world3d_paths *P, wp_task *t, int32_t now)
{
    const bwd_path *ph = &P->paths[t->path];
    const bwd_path_point *c, *nx;
    wp_rec *r = &P->recs[t->rec];
    int64_t el = (int64_t)now - t->start, acc = 0, before = 0;
    int32_t a[3];
    int n = ph->count, i, k;
    if (n <= 1) return 0;
    for (i = 0; i < n; i++) {
        before = acc;
        acc += ph->pt[i].ticks;
        if (acc >= el) break;
    }
    if (i >= n - 1) {
        if (t->mode == 2) return 0;                         /* oneshot: done at the last point */
        if (t->mode == 1) {                                  /* repeat: back to point 0 */
            t->start = now;
            wp_reset(t, ph, now);
            i = 0; el = 0; before = 0;
        } else if (i == n) {                                 /* loop: past the closing segment, wrap */
            el -= acc;
            t->start = (int32_t)(now - el);
            i = 0; before = 0;
        }
    }
    c = &ph->pt[i];
    nx = n - i == 1 ? &ph->pt[0] : &ph->pt[i + 1];
    const int32_t fraction = c->ticks > 0 ? (int32_t)((el - before) * 65536 / c->ticks) : 65536;
    for (k = 0; k < 3; k++) {
        const int32_t delta = (int32_t)((uint32_t)nx->p[k] - (uint32_t)c->p[k]);
        const int32_t offset = (int32_t)(((int64_t)delta * fraction + 32768) >> 16);
        const int32_t target = (int32_t)((uint32_t)c->p[k] + (uint32_t)offset);
        r->local[t->node].t[k] = (float)wp_filter(&t->pos[k], target, now);
    }
    a[0] = (int32_t)((uint32_t)c->pitch << 16);
    a[1] = (int32_t)((uint32_t)c->yaw << 16);
    a[2] = (int32_t)((uint32_t)c->roll << 16);
    if (t->rotate) {
        const uint32_t dx = (uint32_t)nx->p[0] - (uint32_t)c->p[0];
        const uint32_t dy = (uint32_t)nx->p[1] - (uint32_t)c->p[1];
        const uint32_t dz = (uint32_t)nx->p[2] - (uint32_t)c->p[2];
        a[1] = (int32_t)((uint32_t)a[1] + (uint32_t)dos_atan2((int32_t)dx, (int32_t)dz));
        a[0] = (int32_t)((uint32_t)a[0] - (uint32_t)dos_asin((int32_t)(dy << 13)));
    }
    for (k = 0; k < 3; k++) a[k] = wp_angle(&t->ang[k], a[k], now);
    dos_rotation(a[0], a[1], a[2], r->local[t->node].R);
    return 1;
}

/* GBL 0x3b790 normalizes the three rows and then the three columns. */
static void dos_normalize_axis(int32_t matrix[9], int first, int stride)
{
    const double x = matrix[first], y = matrix[first + stride], z = matrix[first + stride * 2];
    const double length = sqrt(x * x + y * y + z * z);
    if (length == 0) return;
    const double scale = (1 << 29) / length;
    matrix[first] = (int32_t)(x * scale);
    matrix[first + stride] = (int32_t)(y * scale);
    matrix[first + stride * 2] = (int32_t)(z * scale);
}

static void dos_normalize(int32_t matrix[9])
{
    for (int i = 0; i < 3; i++) dos_normalize_axis(matrix, i * 3, 1);
    for (int i = 0; i < 3; i++) dos_normalize_axis(matrix, i, 3);
}

/* GBL 0x1e390: rotate the local matrix in its own reference frame. */
static void wp_turn(wp_xf *x, uint8_t *turns, int32_t pitch, int32_t yaw, int32_t roll)
{
    int32_t rotation[9];
    dos_rotation(pitch, yaw, roll, rotation);
    dos_matmul(x->R, x->R, rotation);
    /* The original staggers these passes among objects across the mission. */
    if (++*turns == 128) {
        dos_normalize(x->R);
        *turns = 0;
    }
}

/* one run of a type 0-4 task; 0 = the task ends */
/* A signed x87 store returns the indefinite integer on overflow. */
static int32_t wp_dos_trunc(double value)
{
    return value >= INT32_MIN && value < (double)INT32_MAX + 1 ? (int32_t)value : INT32_MIN;
}

static int wp_run_other(world3d_paths *P, mech3d *world, wp_task *t, int32_t now)
{
    wp_rec *r = &P->recs[t->rec];
    wp_xf *x = &r->local[t->node];
    if (t->type == 0) {   /* spin (0x1000e880, GBL 0x1b652): each angle turns by its rate x elapsed / (seconds x 182) */
        const int32_t ticks = (int32_t)((uint32_t)(now - t->last) << 16);
        const int64_t fraction = (int64_t)ticks / t->spin_period;
        int32_t angles[3];
        t->last = now;
        for (int k = 0; k < 3; k++) angles[k] = (int32_t)(((int64_t)t->spin[k] * fraction + 32768) >> 16);
        wp_turn(x, &r->rotations[t->node], angles[0], angles[1], angles[2]);
        return 1;
    }
    if (t->type == 2) {
        const int64_t dt = (int64_t)(now - t->last) * 65536 / 182;
        t->last = now;
        /* GBL 0x1b9a0 takes whole centimetres before projecting the step. */
        const int32_t step = (int32_t)(((int64_t)t->circle_speed * dt + 32768) >> 16);
        const int32_t distance = step >> 16;
        const int32_t turn = (int32_t)(((int64_t)t->circle_turn * dt + 32768) >> 16);
        x->t[0] += (float)(((int64_t)dos_cos(t->circle_angle) * distance + 32768) >> 29);
        x->t[2] += (float)((-(int64_t)dos_sin(t->circle_angle) * distance + 32768) >> 29);
        wp_turn(x, &r->rotations[t->node], 0, turn, 0);
        t->circle_angle = (int32_t)(((int64_t)t->circle_angle + turn) % (360 * 65536));
        return 1;
    }
    if (t->type == 1) {   /* colour frames (0x1000e6e0): polygon i takes frame (i + now / period) mod n */
        int per = t->period ? (int)t->period : 1, ph = (now / per) % t->nframes, j, o, i;
        for (j = 0; j < t->ncparts; j++) {
            mech3d_part *pp;
            if (t->cparts[j] >= world->part_count) continue;
            pp = &world->parts[t->cparts[j]];
            for (o = 0; o < pp->model.object_count; o++)
                for (i = 0; i < pp->model.objects[o].poly_count; i++) pp->model.objects[o].polys[i].color = t->frames[(i + ph) % t->nframes];
        }
        return 1;
    }
    if (t->type == 4) t->runs++;   /* sound: played by the caller once per run (world3d_paths_sounds) */
    return 1;
}

static void wp_place_parts(world3d_paths *P, mech3d *world, int only_rec, int only_under)
{
    int q;
    for (q = 0; q < P->nparts && q < world->part_count; q++) {
        mech3d_part *pp = &world->parts[q];
        wp_xf w;
        int ri = P->part_rec[q], node = P->part_node[q];
        if (only_rec >= 0) {   /* a destroyed variant's subtree */
            if (strcmp(pp->rec, P->recs[only_rec].rec) != 0 || !wp_under(&P->recs[only_rec], pp->obj_index, only_under)) continue;
            ri = only_rec; node = pp->obj_index;
        } else if (ri < 0) continue;
        if (wp_world(&P->recs[ri], node, &w, 0) != 0) continue;
        pp->pos[0] = (int32_t)lrintf(w.t[0]); pp->pos[1] = (int32_t)lrintf(w.t[1]); pp->pos[2] = (int32_t)lrintf(w.t[2]);
        for (int axis = 0; axis < 9; axis++) pp->rot[axis] = (float)w.R[axis] / (1 << 29);
        pp->has_rot = 1;
    }
}

world3d_paths *world3d_paths_load(prj_archive *a, const char *scene, mech3d *world)
{
    bwd_mission m;
    world3d_paths *P;
    int i, k, q;
    if (!a || !world || bwd_mission_load(a, scene, &m) != 0) return NULL;
    P = calloc(1, sizeof *P);
    if (!P || !(P->paths = calloc(64, sizeof *P->paths))) { free(P); bwd_mission_free(&m); return NULL; }
    for (i = 0; i < m.record_count; i++) {
        const bwd_record *br = &m.records[i];
        int ri = -1;
        if (br->external) continue;
        for (k = 0; k < br->chunk_count; k++) {
            const bwd_chunk *c = &br->chunks[k];
            bwd_tsk tk;
            char mode[96] = "", rot[96] = "", name[96] = "";
            int pi;
            wp_task *t;
            if (strcmp(c->tag, "PTBL") == 0) {
                if (P->npath < 64 && bwd_ptbl_decode(c, &P->paths[P->npath]) == 0) P->npath++;
                continue;
            }
            if (bwd_tsk_decode(c, &tk) != 0 || tk.type < 0 || tk.type == 3 || tk.type > 5 || tk.node < 0 || tk.node >= WP_NODES) continue;
            pi = -1;
            if (tk.type == 5) {
                if (sscanf(tk.params, "%95[^,],%95[^,],%95[^,]", mode, rot, name) < 3) continue;
                for (pi = 0; pi < P->npath && strcmp(P->paths[pi].name, name) != 0; pi++) {}
                if (pi == P->npath) continue;                /* no such path (yet): the task ends at its first run */
            }
            if (ri < 0) {   /* the record's nodes */
                wp_rec *nr = realloc(P->recs, (size_t)(P->nrec + 1) * sizeof *nr);
                int j;
                if (!nr) continue;
                P->recs = nr;
                ri = P->nrec++;
                memset(&P->recs[ri], 0, sizeof P->recs[ri]);
                snprintf(P->recs[ri].rec, sizeof P->recs[ri].rec, "%.10s", br->name);
                for (j = 0; j < br->chunk_count; j++) {
                    bwd_obj o;
                    wp_rec *r = &P->recs[ri];
                    if (bwd_obj_decode(&br->chunks[j], &o) != 0 || o.index < 0 || o.index >= WP_NODES) continue;
                    r->present[o.index] = 1;
                    r->parent[o.index] = o.parent;
                    dos_rotation(o.rotation[0], o.rotation[1], o.rotation[2], r->local[o.index].R);
                    r->local[o.index].t[0] = (float)o.offset[0]; r->local[o.index].t[1] = (float)o.offset[1]; r->local[o.index].t[2] = (float)o.offset[2];
                }
            }
            if (!P->recs[ri].present[tk.node]) continue;
            t = realloc(P->tasks, (size_t)(P->ntask + 1) * sizeof *t);
            if (!t) continue;
            P->tasks = t;
            t = &P->tasks[P->ntask++];
            memset(t, 0, sizeof *t);
            t->type = tk.type; t->rec = ri; t->node = tk.node; t->path = pi; t->period = tk.period;
            if (tk.type != 5) {   /* created at load (0x10008280 mode 0): the start time 0 */
                int ok = 1;
                if (tk.type == 0) {        /* "%f,%f,%f,%f": pitch, yaw, roll degrees per <4th> seconds (x 182 ticks) */
                    float a[3], seconds;
                    ok = sscanf(tk.params, "%f,%f,%f,%f", &a[0], &a[1], &a[2], &seconds) == 4;
                    if (ok) {
                        for (int j = 0; j < 3; j++) t->spin[j] = wp_dos_trunc((double)a[j] * 65536.0 + 0.5);
                        t->spin_period = wp_dos_trunc((double)seconds * 182.0);
                        if (t->spin_period == 0) t->spin_period = 182;
                        P->recs[ri].anim[tk.node] = 1;
                    }
                } else if (tk.type == 2) { /* "%f,%f,%d,%d": radius, seconds per turn, on (the 4th unused) */
                    float rad = 0, secs = 0;
                    int on = 0;
                    ok = sscanf(tk.params, "%f,%f,%d", &rad, &secs, &on) >= 3 && secs != 0 && on;
                    if (ok) {
                        const double turn = 360.0 / secs * 65536.0 + 0.5;
                        const double speed = rad * 6.283185307179586 / secs * 65536.0 + 0.5;
                        /* A stock task can exceed the signed Q16 range. The DOS
                         * FIST store keeps it active with the indefinite value. */
                        t->circle_turn = wp_dos_trunc(turn);
                        t->circle_speed = wp_dos_trunc(speed);
                    }
                    if (ok) P->recs[ri].anim[tk.node] = 1;
                } else if (tk.type == 1) { /* up to 16 comma-separated palette indices, stored << 4 */
                    char buf[128], *s, *e;
                    snprintf(buf, sizeof buf, "%s", tk.params);
                    for (s = strtok_r(buf, ",", &e); s && t->nframes < 16; s = strtok_r(NULL, ",", &e))
                        t->frames[t->nframes++] = (uint16_t)(strtol(s, NULL, 0) << 4);
                    ok = t->nframes > 0;
                } else if (tk.type == 4) { /* "%d,%[^,],%d": range (m x 100), the sound's name, on (absent: on, ASSUMED) */
                    int on = 1, n = sscanf(tk.params, "%d,%23[^,],%d", &t->range, t->snd, &on);
                    t->range *= 100;
                    ok = n >= 2 && on;
                }
                if (!ok) { P->ntask--; continue; }
                continue;
            }
            t->mode = strcmp(mode, "loop") == 0 ? 0 : strcmp(mode, "repeat") == 0 ? 1 : 2;
            t->rotate = strcmp(rot, "rotate") == 0;
            wp_reset(t, &P->paths[pi], 0);
            P->recs[ri].dyn[tk.node] = 1;
        }
    }
    bwd_mission_free(&m);
    if (P->ntask == 0) { world3d_paths_free(P); return NULL; }
    P->nparts = world->part_count;
    P->part_rec = malloc((size_t)(P->nparts > 0 ? P->nparts : 1) * sizeof *P->part_rec);
    P->part_node = malloc((size_t)(P->nparts > 0 ? P->nparts : 1) * sizeof *P->part_node);
    if (!P->part_rec || !P->part_node) { world3d_paths_free(P); return NULL; }
    for (i = 0; i < P->nrec; i++) {   /* the placement: from a part of the record placed by world3d_append (+ BLKX) */
        wp_rec *r = &P->recs[i];
        wp_yaw(&r->place, 0);
        for (q = 0; q < world->part_count; q++) {
            const mech3d_part *pp = &world->parts[q];
            wp_xf rest;
            float yaw = 0;
            int node = pp->obj_index, d;
            if (strcmp(pp->rec, r->rec) != 0 || node < 0 || node >= WP_NODES || !r->present[node]) continue;
            memset(rest.t, 0, sizeof rest.t);
            for (d = 0; d < 64; d++) {   /* the rest chain (offsets turned by the parents' yaw), as wpos() */
                yaw += atan2f((float)r->local[node].R[2], (float)r->local[node].R[8]) * 57.29578f;
                if (d == 0) rest = r->local[node];
                else wp_mul(&r->local[node], &rest, &rest);
                if (wp_root(r, node)) break;
                node = r->parent[node];
            }
            wp_yaw(&r->place, pp->yaw - yaw);   /* part = place x rest: yaw adds, the offset turns */
            wp_mul(&r->place, &rest, &rest);
            for (int axis = 0; axis < 3; axis++) r->place.t[axis] = (float)pp->pos[axis] - rest.t[axis];
            break;
        }
    }
    for (q = 0; q < world->part_count; q++) {
        mech3d_part *pp = &world->parts[q];
        P->part_rec[q] = P->part_node[q] = -1;
        for (i = 0; i < P->nrec; i++)
            if (strcmp(pp->rec, P->recs[i].rec) == 0 && pp->obj_index >= 0 && pp->obj_index < WP_NODES && wp_carried(&P->recs[i], pp->obj_index)) {
                P->part_rec[q] = i; P->part_node[q] = pp->obj_index;
                pp->moving = 1;
                break;
            }
    }
    for (k = 0; k < P->ntask; k++) {   /* colour frames: the node's own model (its render object, 0x10029970) */
        wp_task *t = &P->tasks[k];
        if (t->type != 1) continue;
        for (q = 0; q < world->part_count; q++) {
            mech3d_part *pp = &world->parts[q];
            int *g;
            if (pp->obj_index != t->node || strcmp(pp->rec, P->recs[t->rec].rec) != 0) continue;
            if (!(g = realloc(t->cparts, (size_t)(t->ncparts + 1) * sizeof *g))) break;
            t->cparts = g;
            t->cparts[t->ncparts++] = q;
            pp->moving = 1;   /* redrawn every frame (the actor layer); its collision follows the moving parts' rules */
        }
    }
    world3d_paths_step(P, world, 0);
    return P;
}

int world3d_paths_tasks(const world3d_paths *p) { return p ? p->ntask : 0; }

int world3d_paths_step(world3d_paths *P, mech3d *world, int32_t now)
{
    int i, q, ended = 0, settled = 0;
    if (!P || !world) return 0;
    /* A sound task runs before the motion task on its own node (GBL 0x369b0). */
    for (i = 0; i < P->ntask; i++) {
        wp_task *t = &P->tasks[i];
        if (t->type != 4 || t->ended || now < t->due) continue;
        wp_xf w;
        t->sound_pos_ok = wp_world(&P->recs[t->rec], t->node, &w, 0) == 0;
        if (t->sound_pos_ok) memcpy(t->sound_pos, w.t, sizeof w.t);
    }
    for (i = 0; i < P->ntask; i++) {
        wp_task *t = &P->tasks[i];
        if (t->ended) { ended |= t->ended == 1; t->ended = 2; continue; }   /* 1: ended since the last step */
        if (now < t->due) continue;
        t->due = (int64_t)now + t->period;                  /* 0x100083d0: next run at now + period */
        if (!(t->type == 5 ? wp_run(P, t, now) : wp_run_other(P, world, t, now))) { t->ended = 2; ended = 1; }
    }
    wp_place_parts(P, world, -1, -1);
    for (q = 0; ended && q < P->nparts && q < world->part_count; q++) {   /* parts no running task carries: fixed again */
        int ri = P->part_rec[q], live = 0;
        if (ri < 0) continue;
        for (i = 0; i < P->ntask && !live; i++)
            if (P->tasks[i].rec == ri && !P->tasks[i].ended && (P->tasks[i].type == 5 || P->tasks[i].type == 0 || P->tasks[i].type == 2)
                && wp_under(&P->recs[ri], P->part_node[q], P->tasks[i].node)) live = 1;
        if (live) continue;
        P->part_rec[q] = P->part_node[q] = -1;
        for (i = 0; i < P->ntask && !live; i++) {   /* still colour-animated: stays on the per-frame layer */
            int j;
            if (P->tasks[i].type != 1 || P->tasks[i].ended) continue;
            for (j = 0; j < P->tasks[i].ncparts; j++) if (P->tasks[i].cparts[j] == q) live = 1;
        }
        if (live) continue;
        world->parts[q].moving = 0;
        settled++;
    }
    return settled;
}

int world3d_paths_node_pos(const world3d_paths *P, const char *rec, int node, float out[3])
{
    int i;
    wp_xf w;
    if (!P || !rec) return -1;
    for (i = 0; i < P->nrec; i++)
        if (strcasecmp(P->recs[i].rec, rec) == 0) {
            if (wp_world(&P->recs[i], node, &w, 0) != 0) return -1;
            out[0] = w.t[0]; out[1] = w.t[1]; out[2] = w.t[2];
            return 0;
        }
    return -1;
}

void world3d_paths_shift(world3d_paths *P, mech3d *world, const char *rec, float dx, float dy, float dz)
{
    if (!P || !world || !rec) return;
    int found = 0;
    for (int i = 0; i < P->nrec; i++) {
        if (strcasecmp(P->recs[i].rec, rec) != 0) continue;
        found = 1;
        P->recs[i].place.t[0] += dx; P->recs[i].place.t[1] += dy; P->recs[i].place.t[2] += dz;
        for (int j = 0; j < P->ntask; j++) {
            wp_task *t = &P->tasks[j];
            if (t->rec != i || !t->sound_pos_ok) continue;
            t->sound_pos[0] += dx; t->sound_pos[1] += dy; t->sound_pos[2] += dz;
        }
    }
    if (found) wp_place_parts(P, world, -1, -1);
}

int world3d_paths_destroyed(world3d_paths *P, mech3d *world, int intact, int destroyed)
{
    wp_rec *r;
    wp_xf w;
    int ri, node, i, dn;
    if (!P || !world || intact < 0 || intact >= P->nparts || intact >= world->part_count) return 0;
    if ((ri = P->part_rec[intact]) < 0) {   /* not carried: its own tasks (colour frames, sounds) and those below it end */
        for (ri = 0; ri < P->nrec && strcmp(P->recs[ri].rec, world->parts[intact].rec) != 0; ri++) {}
        node = world->parts[intact].obj_index;
        if (ri == P->nrec || node < 0 || node >= WP_NODES) return 0;
        for (i = 0; i < P->ntask; i++)
            if (P->tasks[i].rec == ri && !P->tasks[i].ended && wp_under(&P->recs[ri], P->tasks[i].node, node)) P->tasks[i].ended = 1;
        return 0;
    }
    r = &P->recs[ri];
    node = P->part_node[intact];
    for (i = 0; i < P->ntask; i++)
        if (P->tasks[i].rec == ri && !P->tasks[i].ended && wp_under(r, P->tasks[i].node, node)) P->tasks[i].ended = 1;
    if (destroyed < 0 || destroyed >= world->part_count || strcmp(world->parts[destroyed].rec, r->rec) != 0) return 0;
    dn = world->parts[destroyed].obj_index;
    if (dn < 0 || dn >= WP_NODES || !r->present[dn] || wp_world(r, node, &w, 0) != 0) return 0;
    r->over[dn] = 1;
    r->over_xf[dn] = w;
    wp_place_parts(P, world, ri, dn);
    return 1;
}

void world3d_paths_free(world3d_paths *P)
{
    int i;
    if (!P) return;
    for (i = 0; i < P->ntask; i++) free(P->tasks[i].cparts);
    free(P->recs); free(P->paths); free(P->tasks); free(P->part_rec); free(P->part_node);
    free(P);
}

int world3d_paths_sounds(const world3d_paths *P, world3d_sound *out, int max)
{
    int i, n = 0;
    if (!P) return 0;
    for (i = 0; i < P->ntask && n < max; i++) {
        const wp_task *t = &P->tasks[i];
        if (t->type != 4 || t->ended || !t->sound_pos_ok) continue;
        memcpy(out[n].pos, t->sound_pos, sizeof t->sound_pos);
        out[n].range = t->range;
        out[n].task = i;
        out[n].runs = t->runs;
        snprintf(out[n].name, sizeof out[n].name, "%s", t->snd);
        n++;
    }
    return n;
}

unsigned mech3d_fly_mask(const int loc_gone[8])
{
    unsigned m = 0;
    int l;
    for (l = 0; l < 8; l++) if (loc_gone[l]) m |= 1u << (l + 1);
    return m & MECH3D_FLY_LOCS;
}

int mech3d_fly_loc(const mech3d *m, int q, unsigned mask)
{
    int node, guard, k, j;
    if (!mask || q < 0 || q >= m->part_count) return 0;
    if (m->parts[q].group >= 1 && m->parts[q].group <= 8 && (mask >> m->parts[q].group & 1)) return m->parts[q].group;
    node = m->parts[q].node;
    for (guard = 0; node >= 0 && guard < MECH3D_MAX_NODES; guard++) {
        int par = -1;
        for (j = 0; j < m->part_count; j++)   /* the location of the part on this node */
            if (m->parts[j].node == node && m->parts[j].group >= 1 && m->parts[j].group <= 8) {
                if (mask >> m->parts[j].group & 1) return m->parts[j].group;
                break;
            }
        for (k = 0; k < m->skel_count; k++) if (m->skel_index[k] == node) { par = m->skel_parent[k]; break; }
        if (par == node) break;
        node = par;
    }
    return 0;
}

/* ---- the Titanium edition's models (TEXTURES TITANIUM; drawing only) ------------------------------------------ */

/* The Titanium POLY records are in the DOS layout: no stored normals. Its engine makes them at load (mercsw 0x10074xxx ->
 * 0x10003df0) in the model's own frame, and never turns them with the object: the lights (0x1002ecaa) take the vertex's
 * +0x40 normal as it is (copied by 0x10056860), while the transform 0x10004934 moves only the positions and the
 * polygons' normals to the world - so an object is lit as if it stood unturned (glr.c draws them so).
 * Each polygon's normal (0x10004127): a triangle's -((v1 - v0) x (v2 - v1)) normalised (0x10046439); with more corners
 * the longest edge a - b (the engine's length 0x100462fe, from the last corner round) and, of the other corners from
 * the last, the one making the largest triangle a, b, c (stopping at one whose |cross| root passes 16) - its normal;
 * under 3 corners (1, 0, 0). Polygons from the last to the first add theirs to each corner's vertex normal, which is
 * normalised at once by 0x100462fe's length (largest component + a quarter of the others, 0x1004650b) - so the result
 * is not quite unit length off the axes (up to ~1.15), as in the engine. The winding: (v1 - v0) x (v2 - v0) points into
 * the mesh for most faces (Titanium MD1*: 187 of 226, TW1*: 213 / 247, S_1*: 10152 / 14031 against the face centre),
 * the engine's negation outward. */
static float ti_len3(float x, float y, float z)   /* engine 0x100462fe */
{
    float a = fabsf(x), b = fabsf(y), c = fabsf(z), m = a > b ? (a > c ? a : c) : (b > c ? b : c);
    return m + (a + b + c - m) * 0.25f;
}
static float ti_tri_normal(const wtb_vertex *p0, const wtb_vertex *p1, const wtb_vertex *p2, float n[3])   /* 0x10046439 */
{
    float ax = (float)(p1->x - p0->x), ay = (float)(p1->y - p0->y), az = (float)(p1->z - p0->z);
    float bx = (float)(p2->x - p1->x), by = (float)(p2->y - p1->y), bz = (float)(p2->z - p1->z);
    float x = -(ay * bz - by * az), y = -(az * bx - bz * ax), z = -(ax * by - bx * ay), l = sqrtf(x * x + y * y + z * z);
    if (l > 0) { n[0] = x / l; n[1] = y / l; n[2] = z / l; }
    return sqrtf(l);
}
static void ti_face_normal(const wtb_object *o, const wtb_poly *q, float n[3])   /* 0x10004127 */
{
    n[0] = 1; n[1] = 0; n[2] = 0;
    if (q->n < 3) return;
    if (q->n == 3) { ti_tri_normal(&o->verts[q->idx[0]], &o->verts[q->idx[1]], &o->verts[q->idx[2]], n); return; }
    {
        const wtb_vertex *prev = &o->verts[q->idx[0]], *ea = NULL, *eb = NULL;
        float best = 0, area = -1;
        int c;
        for (c = q->n - 1; c >= 0; c--) {
            const wtb_vertex *cur = &o->verts[q->idx[c]];
            float l = ti_len3((float)(prev->x - cur->x), (float)(prev->y - cur->y), (float)(prev->z - cur->z));
            if (l > best) { best = l; ea = cur; eb = prev; }
            prev = cur;
        }
        if (!ea || sqrtf(best) < 1e-7f) return;
        for (c = q->n - 1; c >= 0; c--) {
            const wtb_vertex *cv = &o->verts[q->idx[c]];
            float t[3] = {1, 0, 0}, s;
            if (cv == ea || cv == eb) continue;
            s = ti_tri_normal(ea, eb, cv, t);
            if (s > area) { area = s; memcpy(n, t, sizeof t); }
            if (s > 16.0f) break;
        }
    }
}
void mech3d_ti_normals(wtb_model *m)
{
    int oi, k, j;
    for (oi = 0; m && oi < m->object_count; oi++) {
        wtb_object *o = &m->objects[oi];
        for (k = 0; k < o->vert_count; k++) o->verts[k].normal[0] = o->verts[k].normal[1] = o->verts[k].normal[2] = 0;
        for (k = o->poly_count - 1; k >= 0; k--) {
            wtb_poly *q = &o->polys[k];
            float n[3];
            ti_face_normal(o, q, n);
            memcpy(q->normal, n, sizeof n);   /* (kept for the palette shade, glr.c; has_normal stays 0) */
            for (j = q->n - 1; j >= 0; j--) {
                float *vn = o->verts[q->idx[j]].normal, l;
                vn[0] += n[0]; vn[1] += n[1]; vn[2] += n[2];
                l = ti_len3(vn[0], vn[1], vn[2]);
                if (l > 1e-7f) { vn[0] /= l; vn[1] /= l; vn[2] /= l; }
            }
        }
    }
}

int mech3d_ti_load(prj_archive *ti, const char *record, int repr, mech3d *out)
{
    int i;
    if (!ti || mech3d_load(ti, record, repr, out) != 0) return -1;
    for (i = 0; i < out->part_count; i++) {
        out->parts[i].ti = 1;
        if (!out->parts[i].model.extended) mech3d_ti_normals(&out->parts[i].model);
    }
    return 0;
}

/* A world object's Titanium model placed as the DOS object (DOS GBL decides placement and motion, Titanium gives the model
 * only; the model is drawn at the DOS part's position and carried by its paths):
 * - the Titanium record places it as GBL's does (same OBJ scale, offset, parent and rotation): its vertices x that scale,
 *   as the editions build a world model (world3d_append; mercsw's loader not traced - INFERRED);
 * - placed otherwise, its vertices were made for Titanium's own placement and do not fit the DOS one: the model is fitted
 *   per axis into the box the DOS model (with its OBJ scale) fills. JESSARE1's hangar door halves S_1DOORA / B: the same
 *   vertices, GBL OBJ scale 2, 1, 1, Titanium's 1, 1, 1 (and its own door paths) - at Titanium's scale the halves were half
 *   as wide and the opening's left part stood open; the fit is GBL's x 2. BRANARE2's lift V_1PLTFR (GBL scale 3, 1, 3 at
 *   600, 4251, 600 off the dropship; Titanium scale 1 at 0, 0, 0 with the placement in its vertices, ~2.5 x the size) and
 *   the lift tube V_1PLTTB: drawn ~17 m above GBL's platform before. (ASSUMED: the fit - Titanium's engine has no DOS
 *   placement to follow; the box is what GBL's placement fixes.) */
static void ti_world_place(wtb_model *m, const mech3d_part *p, const bwd_obj *o)
{
    int k, ob, q, same = o && o->parent == p->parent_obj, ts[3], ds[3];
    float dlo[3] = {1e30f, 1e30f, 1e30f}, dhi[3] = {-1e30f, -1e30f, -1e30f}, tlo[3] = {1e30f, 1e30f, 1e30f}, thi[3] = {-1e30f, -1e30f, -1e30f};
    float mul[3], add[3];
    for (k = 0; k < 3; k++) {
        ts[k] = o && o->scale[k] ? o->scale[k] : 1;
        ds[k] = p->obj_scale[k] ? p->obj_scale[k] : 1;
        if (!o || ts[k] != ds[k] || o->offset[k] != p->obj_offset[k] || o->rotation[k] != p->obj_rot[k]) same = 0;
    }
    for (ob = 0; ob < p->model.object_count; ob++)
        for (q = 0; q < p->model.objects[ob].vert_count; q++) {
            const wtb_vertex *v = &p->model.objects[ob].verts[q];
            float c[3]; c[0] = (float)v->x; c[1] = (float)v->y; c[2] = (float)v->z;
            for (k = 0; k < 3; k++) { if (c[k] < dlo[k]) dlo[k] = c[k]; if (c[k] > dhi[k]) dhi[k] = c[k]; }
        }
    for (ob = 0; ob < m->object_count; ob++)
        for (q = 0; q < m->objects[ob].vert_count; q++) {
            const wtb_vertex *v = &m->objects[ob].verts[q];
            float c[3]; c[0] = (float)v->x; c[1] = (float)v->y; c[2] = (float)v->z;
            for (k = 0; k < 3; k++) { if (c[k] < tlo[k]) tlo[k] = c[k]; if (c[k] > thi[k]) thi[k] = c[k]; }
        }
    if (same || dlo[0] > dhi[0] || tlo[0] > thi[0] || (o && (o->rotation[0] != p->obj_rot[0] || o->rotation[1] != p->obj_rot[1] || o->rotation[2] != p->obj_rot[2]))) {
        if (ts[0] == 1 && ts[1] == 1 && ts[2] == 1) return;   /* (rotated differently, or nothing to fit: the record's scale) */
        for (ob = 0; ob < m->object_count; ob++)
            for (q = 0; q < m->objects[ob].vert_count; q++) {
                wtb_vertex *v = &m->objects[ob].verts[q];
                v->x *= ts[0]; v->y *= ts[1]; v->z *= ts[2];
            }
        return;
    }
    for (k = 0; k < 3; k++) {
        mul[k] = thi[k] - tlo[k] > 0.5f ? (dhi[k] - dlo[k]) / (thi[k] - tlo[k]) : 1.0f;
        add[k] = (dlo[k] + dhi[k]) * 0.5f - (tlo[k] + thi[k]) * 0.5f * mul[k];
    }
    if (mw2_development_env("MW2_TI_LOG")) printf("titanium: fitted %s obj %d %s x %.2f %.2f %.2f + %.0f %.0f %.0f\n", p->rec, p->obj_index, p->model_name,   /* TEST hook */
                                     (double)mul[0], (double)mul[1], (double)mul[2], (double)add[0], (double)add[1], (double)add[2]);
    for (ob = 0; ob < m->object_count; ob++)
        for (q = 0; q < m->objects[ob].vert_count; q++) {
            wtb_vertex *v = &m->objects[ob].verts[q];
            v->x = (int32_t)lrintf((float)v->x * mul[0] + add[0]);
            v->y = (int32_t)lrintf((float)v->y * mul[1] + add[1]);
            v->z = (int32_t)lrintf((float)v->z * mul[2] + add[2]);
        }
}

int world3d_ti_attach(prj_archive *ti, mech3d *world, wtb_model **store)
{
    char rec[11] = "";
    bwd_chunk *chunks = NULL;
    prj_record r;
    int have = 0, nc = 0, i, k, poly, found = 0;
    *store = NULL;
    if (!ti || !world || world->part_count <= 0 || (poly = prj_find_type(ti, "POLY")) < 0) return 0;
    if (!(*store = calloc((size_t)world->part_count, sizeof **store))) return 0;
    memset(&r, 0, sizeof r);
    for (i = 0; i < world->part_count; i++) {
        mech3d_part *p = &world->parts[i];
        prj_record mr;
        p->ti_model = NULL;
        p->ti_insignia = 0;
        if (!p->rec[0] || strncasecmp(p->rec, "MW2_", 4) == 0) continue;   /* (the shared effect pools: laid out anew) */
        if (p->scrg) {
            /* a scrub patch (SCRG): the Titanium build's scenes include none - its SCN1 records for all 59 of the 3D
             * editions' missions leave out their xxxxSCRI (checked record by record), and its archive lacks most of
             * their models - so nothing is drawn there (the 3D editions' bitmaps, cyan-keyed, are not Titanium's) */
            p->ti_model = &(*store)[i];
            found++;
            continue;
        }
        if (strcmp(rec, p->rec) != 0) {   /* the part's record in the Titanium archive (parts come record by record) */
            if (have) { free(chunks); chunks = NULL; prj_record_free(&r); have = 0; }
            snprintf(rec, sizeof rec, "%s", p->rec);
            nc = 0;
            if (prj_read_named(ti, "BWD", rec, &r) == PRJ_OK) {
                have = 1;
                nc = bwd_chunks(r.data, r.size, NULL, 0);
                if (nc > 0 && (chunks = calloc((size_t)nc, sizeof *chunks))) bwd_chunks(r.data, r.size, chunks, nc);
                else nc = 0;
            }
        }
        {   /* its insignia slot 0x3f (mercsw 0x100748ab, a world object's model loaded with the slot remap on - an object
             * a GT chunk joined to a structure, 0x1005fad3; created after the load, so in a BLK, 0x10071e50 / 0x10008ccf):
             * + the structure's team (0x1025f44c: the AFFL value before its GT, 0x100714d3 -> 0x10072766) unless -1. Its
             * camouflage slots stay (0x100749d0 adds 0: the offset is read after the add). In the 59 missions only the
             * dropships' decals use 0x3f, all with AFFL 0 or no GT. */
            int affl = -1, inblk = 0;
            for (k = 0; k < nc; k++) {
                const uint8_t *d = chunks[k].data;
                if (strcmp(chunks[k].tag, "BLK") == 0) inblk = 1;
                else if (strcmp(chunks[k].tag, "ENDB") == 0) inblk = 0;
                else if (strcmp(chunks[k].tag, "AFFL") == 0 && chunks[k].size >= 4) affl = (int32_t)((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24);
                else if (strcmp(chunks[k].tag, "GT") == 0 && chunks[k].size >= 4 && inblk && affl != -1) {
                    int a = (int16_t)(d[0] | d[1] << 8), b = (int16_t)(d[2] | d[3] << 8);
                    if (a == p->obj_index || b == p->obj_index) p->ti_insignia = affl;
                }
            }
        }
        {
            bwd_obj o, o2;
            int at = -1, placed = 1, id = strcasecmp(p->model_name, "DUMMY") != 0 ? prj_find_id(ti, poly, p->model_name) : -1;
            for (k = 0; k < nc && at < 0; k++)
                if (bwd_obj_decode(&chunks[k], &o) == 0 && o.index == p->obj_index) at = k;
            if (at < 0) continue;   /* (no object at that index: the mission archive's own model) */
            /* the Titanium record's object at the same OBJ index - unless that is another model and the record places the
             * DOS object's own model elsewhere: then that one (the Titanium records of some GBL scenes are laid out
             * differently: SACHARE1 has GBL's falling waterfall slices T_1WAFLA / T_1WAFLT and the fall T_1WTFLW at indices
             * 3-12, Titanium its fixed slices T_1WAFLB-T at 4-22 - by index, slice T_1WAFLB (60 m up) stood in for
             * T_1WAFLT and slice T_1WAFLE for the whole fall; CATHDRP1 and the other dropships lack V_1PLTFR, the
             * following objects one index lower) */
            if (id >= 0 && o.model != (uint16_t)id) {
                int moved = 0;
                for (k = 0; k < nc && !moved; k++)
                    if (bwd_obj_decode(&chunks[k], &o2) == 0 && o2.model == (uint16_t)id) { o = o2; moved = 1; }
                if (!moved && prj_read(ti, poly, o.model, &mr) == PRJ_OK) {
                    /* not placed there, and the model at the index is one the DOS record places as another object
                     * (SACHARE1 index 9: GBL T_1WAFLA, Titanium T_1WAFLG - GBL's index 19): not a renamed object - the
                     * Titanium archive's model of the DOS name, unplaced by its record */
                    int j;
                    for (j = 0; j < world->part_count && placed; j++)
                        if (j != i && strcmp(world->parts[j].rec, p->rec) == 0 && strcasecmp(world->parts[j].model_name, mr.name) == 0) placed = 0;
                    prj_record_free(&mr);
                }
            }
            if (prj_read(ti, poly, placed ? o.model : (uint16_t)id, &mr) != PRJ_OK) {
                /* the Titanium record places a model its archive lacks (TNJ1SCRI's scrub TNJ1SCR1): nothing to draw there
                 * (ASSUMED: the engine draws no model it cannot load) - an empty model */
                if (placed) { p->ti_model = &(*store)[i]; found++; }
                continue;
            }
            {
                /* the same object renamed (S_BTFCTL -> S_1TFCTL, SAATFBSA -> SA1TFBSA, S_1BQDGQ -> S_1BLDGQ, V_BDRPWS ->
                 * V_1DRPW: at most 2 characters differ); the effect pool MW2_SHT1 is laid out differently (LAS0_0 there
                 * is XPL0_0 here) and TRNJAREA's flags are wind socks: those differ more and are left alone */
                int diff = 0, l1 = (int)strlen(p->model_name), l2 = (int)strlen(mr.name), q2;
                for (q2 = 0; q2 < (l1 > l2 ? l1 : l2); q2++)
                    if (q2 >= l1 || q2 >= l2 || toupper((unsigned char)p->model_name[q2]) != toupper((unsigned char)mr.name[q2])) diff++;
                if (diff <= 2 && strcasecmp(mr.name, "DUMMY") != 0 && wtb_parse(mr.data, mr.size, &(*store)[i]) == 0 && (*store)[i].object_count > 0) {
                    ti_world_place(&(*store)[i], p, placed ? &o : NULL);
                    if (!(*store)[i].extended) mech3d_ti_normals(&(*store)[i]);
                    p->ti_model = &(*store)[i];
                    found++;
                }
                prj_record_free(&mr);
            }
        }
    }
    if (have) { free(chunks); prj_record_free(&r); }
    return found;
}

void world3d_ti_free(wtb_model *store, int count)
{
    int i;
    if (!store) return;
    for (i = 0; i < count; i++) wtb_free(&store[i]);
    free(store);
}

int mech3d_part_in_tree(const mech3d *m, int part, int root)
{
    if (root < 0 || root >= m->part_count || part < 0 || part >= m->part_count) return 0;
    if (strcmp(m->parts[part].rec, m->parts[root].rec) != 0) return 0;
    for (int depth = 0; depth < 16 && part >= 0; depth++) {
        const mech3d_part *p = &m->parts[part];
        int parent;
        if (part == root) return 1;
        if (p->parent_obj < 0) break;
        for (parent = 0; parent < m->part_count; parent++)
            if (m->parts[parent].obj_index == p->parent_obj && strcmp(m->parts[parent].rec, p->rec) == 0) break;
        part = parent < m->part_count ? parent : -1;
    }
    return 0;
}
