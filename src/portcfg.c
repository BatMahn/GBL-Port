#include "portcfg.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"   /* paths are bounded by PORTCFG_PATH by design */
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <errno.h>
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
#endif

void portcfg_defaults(portcfg *c)
{
    memset(c, 0, sizeof *c); c->mode = 0; c->aa = 4; c->speed = 0.85f;
    c->vsync = 1;
    c->renderer = PORTCFG_ED_DOS;   /* the DOS look by default */
}

static int exists(const char *p) { struct stat st; return p && p[0] && stat(p, &st) == 0; }
static int is_dir(const char *p) { struct stat st; return p && p[0] && stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return p && p[0] && stat(p, &st) == 0 && S_ISREG(st.st_mode); }
static void mkdirs(const char *path)
{
    char tmp[PORTCFG_PATH], *q;
    snprintf(tmp, sizeof tmp, "%s", path);
    for (q = tmp + 1; *q; q++) if (*q == '/' || *q == '\\') { char sep = *q; *q = 0; mkdir(tmp, 0755); *q = sep; }
    mkdir(tmp, 0755);
}
/* a file in a folder, matching the name case-insensitively (DOS names) */
static int find_ci(const char *dir, const char *name, char *out, size_t outlen)
{
    char p[PORTCFG_PATH * 3];
    char lower[256], upper[256];
    size_t i;
    for (i = 0; name[i] && i < 255; i++) { lower[i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]); upper[i] = (char)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]); }
    lower[i] = upper[i] = 0;
    snprintf(p, sizeof p, "%s/%s", dir, name); if (exists(p)) { snprintf(out, outlen, "%s", p); return 1; }
    snprintf(p, sizeof p, "%s/%s", dir, upper); if (exists(p)) { snprintf(out, outlen, "%s", p); return 1; }
    snprintf(p, sizeof p, "%s/%s", dir, lower); if (exists(p)) { snprintf(out, outlen, "%s", p); return 1; }
#ifndef _WIN32
    {   /* any other case (a folder copied from Windows, which ignores it: "Install", "Cd", "Track02.MP3" ...) */
        DIR *d = opendir(dir);
        struct dirent *e;
        int ok = 0;
        if (!d) return 0;
        while (!ok && (e = readdir(d)) != NULL)
            if (strcasecmp(e->d_name, name) == 0) {
                snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
                if (exists(p)) { snprintf(out, outlen, "%s", p); ok = 1; }
            }
        closedir(d);
        return ok;
    }
#else
    return 0;   /* (the file system ignores case) */
#endif
}
int portcfg_find_ci(const char *dir, const char *name, char *out, size_t outlen) { return find_ci(dir, name, out, outlen); }
/* a sub-folder of dir in any letter case: its path in out (as given when there is none) */
static int dir_ci(const char *dir, const char *name, char *out, size_t outlen)
{
    if (find_ci(dir, name, out, outlen) && is_dir(out)) return 1;
    snprintf(out, outlen, "%s/%s", dir, name);
    return 0;
}

/* the config folder / file, the game folder's default name, the disc's data folder (gbl's; portcfg_set_app may name
 * others) */
static const char *app_cfgdir = "gblport", *app_cfgfile = "gblport.cfg", *app_game = "GBL-game", *app_cddata = "GBL";
void portcfg_set_app(const char *cfgdir, const char *cfgfile, const char *game_folder, const char *cd_data)
{
    app_cfgdir = cfgdir; app_cfgfile = cfgfile; app_game = game_folder; app_cddata = cd_data;
}
const char *portcfg_cd_data(void) { return app_cddata; }
const char *portcfg_game_folder(void) { return app_game; }

const char *portcfg_file(void)
{
    static char path[PORTCFG_PATH];
    const char *home = getenv("HOME"), *xdg = getenv("XDG_CONFIG_HOME");
    if (getenv("MW2_CONFIG")) { snprintf(path, sizeof path, "%s", getenv("MW2_CONFIG")); return path; }   /* tests */
#if defined(_WIN32)
    {   /* %APPDATA%\gblport\gblport.cfg */
        const char *appdata = getenv("APPDATA");
        if (!appdata || !appdata[0]) appdata = getenv("USERPROFILE");
        snprintf(path, sizeof path, "%s/%s/%s", appdata ? appdata : ".", app_cfgdir, app_cfgfile);
        (void)home; (void)xdg;
    }
#elif defined(__APPLE__)
    snprintf(path, sizeof path, "%s/Library/Application Support/%s/%s", home ? home : ".", app_cfgdir, app_cfgfile);
    (void)xdg;
#else
    if (xdg && xdg[0]) snprintf(path, sizeof path, "%s/%s/%s", xdg, app_cfgdir, app_cfgfile);
    else snprintf(path, sizeof path, "%s/.config/%s/%s", home ? home : ".", app_cfgdir, app_cfgfile);
#endif
    return path;
}

int portcfg_load(const char *unused, portcfg *c)
{
    char line[PORTCFG_PATH + 32];
    FILE *f;
    (void)unused;
    portcfg_defaults(c);
    if (!(f = fopen(portcfg_file(), "r"))) return -1;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v || line[0] == '#') continue;
        *v++ = 0;
        v[strcspn(v, "\r\n")] = 0;
#define STR(k) else if (strcmp(line, #k) == 0) snprintf(c->k, sizeof c->k, "%s", v)
        if (strcmp(line, "resolution") == 0) {
            if (strcmp(v, "desktop") == 0) c->mode = 0;
            else if (strcmp(v, "window") == 0) c->mode = 1;
            else if (sscanf(v, "%dx%d", &c->w, &c->h) == 2 && c->w > 0 && c->h > 0) c->mode = 2;
        } else if (strcmp(line, "speed") == 0) {
            float sp = (float)atof(v);
            if (sp >= 0.5f && sp <= 1.5f) c->speed = sp;
        } else if (strcmp(line, "render") == 0) {
            int rw = 0, rh = 0;
            c->render_full_native = strcmp(v, "full-native") == 0;
            if (sscanf(v, "%dx%d", &rw, &rh) == 2 && ((rw == 320 && rh == 200) || (rw == 640 && rh == 480) || (rw == 1024 && rh == 768))) { c->render_w = rw; c->render_h = rh; }
            else c->render_w = c->render_h = 0;
        } else if (strcmp(line, "aa") == 0) {
            int a = atoi(v);
            c->aa = a >= 8 ? 8 : a >= 4 ? 4 : a >= 2 ? 2 : 0;
        } else if (strcmp(line, "mission_log") == 0) {
            c->mission_log = strcmp(v, "1") == 0;
        } else if (strcmp(line, "vsync") == 0) {
            if (strcmp(v, "0") == 0 || strcmp(v, "1") == 0) c->vsync = v[0] == '1';
        } else if (strcmp(line, "system_shortcuts") == 0) c->system_shortcuts = strcmp(v, "allow") == 0;
        else if (strcmp(line, "hud_layout") == 0) c->hud_original = strcmp(v, "original") == 0;
        else if (strcmp(line, "dos_shading") == 0 || strcmp(line, "dos_sky") == 0) c->dos_sky_smooth = strcmp(v, "smooth") == 0;   /* (dos_sky=: its older name) */
        else if (strcmp(line, "gpu") == 0) c->gpu = strcmp(v, "d3d12") == 0 ? PORTCFG_GPU_D3D12 : strcmp(v, "vulkan") == 0 ? PORTCFG_GPU_VULKAN : PORTCFG_GPU_AUTO;
        else if (strcmp(line, "videos") == 0) {
            int k;
            for (k = 0; k < PORTCFG_VID_COUNT; k++) if (strcmp(v, PORTCFG_VID_NAME[k]) == 0) c->videos = k;
        }
        else if (strcmp(line, "video_fit") == 0) {
            int k;
            for (k = 0; k < PORTCFG_FIT_COUNT; k++) if (strcmp(v, PORTCFG_FIT_NAME[k]) == 0) c->video_fit = k;
        }
        else if (strcmp(line, "renderer") == 0) {   /* dos | enhanced | titanium (anything else: DOS) */
            int e, look = PORTCFG_GBL_DOS;
            for (e = 0; e < PORTCFG_GBL_COUNT; e++) if (strcmp(v, PORTCFG_GBL_NAME[e]) == 0) look = e;
            portcfg_gbl_set_look(c, look);
        }
        else if (strcmp(line, "edition") == 0 || strcmp(line, "textures") == 0) {}   /* (MW2's keys; textures= ignored as
                                                                                     * before: the DOS archive is resolved) */
        STR(game); STR(install); STR(cd); STR(music); STR(models); STR(titanium);
#undef STR
    }
    fclose(f);
    return 0;
}

int portcfg_save(const char *unused, const portcfg *c)
{
    char dir[PORTCFG_PATH], *slash;
    FILE *f;
    (void)unused;
    snprintf(dir, sizeof dir, "%s", portcfg_file());
    if ((slash = strrchr(dir, '/'))) { *slash = 0; mkdirs(dir); }
    if (!(f = fopen(portcfg_file(), "w"))) return -1;
    fprintf(f, "# Ghost Bear's Legacy port settings (see portcfg.h). Paths left out are taken from the game folder.\n");
    if (c->game[0]) fprintf(f, "game=%s\n", c->game);
#define OPT(k) if (c->k[0]) fprintf(f, #k "=%s\n", c->k)
    OPT(install); OPT(cd); OPT(music); OPT(models); OPT(titanium);
#undef OPT
    if (c->mode == 0) fprintf(f, "resolution=desktop\n");
    else if (c->mode == 1) fprintf(f, "resolution=window\n");
    else fprintf(f, "resolution=%dx%d\n", c->w, c->h);
    fprintf(f, "aa=%d\n", c->aa);
    fprintf(f, "vsync=%d\n", c->vsync);
    if (c->mission_log) fprintf(f, "mission_log=1\n");
    if (c->render_w) fprintf(f, "render=%dx%d\n", c->render_w, c->render_h);
    else fprintf(f, "render=%s\n", c->render_full_native ? "full-native" : "native");
    fprintf(f, "speed=%.2f\n", (double)(c->speed > 0 ? c->speed : 0.85f));
    fprintf(f, "renderer=%s\n", PORTCFG_GBL_NAME[portcfg_gbl_look(c)]);   /* the three looks */
    fprintf(f, "system_shortcuts=%s\n", c->system_shortcuts ? "allow" : "block");
    fprintf(f, "hud_layout=%s\n", c->hud_original ? "original" : "wide");
    fprintf(f, "dos_shading=%s\n", c->dos_sky_smooth ? "smooth" : "dithered");
    if (c->gpu != PORTCFG_GPU_AUTO) fprintf(f, "gpu=%s\n", c->gpu == PORTCFG_GPU_D3D12 ? "d3d12" : "vulkan");   /* (auto: not written) */
    fprintf(f, "videos=%s\n", PORTCFG_VID_NAME[c->videos >= 0 && c->videos < PORTCFG_VID_COUNT ? c->videos : 0]);
    fprintf(f, "video_fit=%s\n", PORTCFG_FIT_NAME[c->video_fit >= 0 && c->video_fit < PORTCFG_FIT_COUNT ? c->video_fit : 0]);
    const int write_failed = ferror(f);
    return fclose(f) != 0 || write_failed ? -1 : 0;
}

int portcfg_is_game_dir(const char *dir)
{
    static const char *const required[] = {"DATABASE.MW2", "MW2.PRJ"};
    char roots[3][PORTCFG_PATH] = {{0}}, path[PORTCFG_PATH];
    if (!is_dir(dir)) return 0;
    if (!dir_ci(dir, "install", roots[0], sizeof roots[0]))
        snprintf(roots[0], sizeof roots[0], "%s", dir);
    if (dir_ci(dir, "cd", roots[2], sizeof roots[2]))
        dir_ci(roots[2], app_cddata, roots[1], sizeof roots[1]);
    else roots[2][0] = '\0';
    /* An empty install directory is valid when the disc supplies the data.
     * Reject unrelated folders with equally named subdirectories. */
    for (size_t i = 0; i < sizeof required / sizeof *required; i++) {
        int found = 0;
        for (size_t k = 0; k < sizeof roots / sizeof *roots && !found; k++)
            found = roots[k][0] && find_ci(roots[k], required[i], path, sizeof path) && is_file(path);
        if (!found) return 0;
    }
    return 1;
}

int portcfg_app_folder(const char *exe_dir, char *out, size_t n)
{
    /* SDL_GetBasePath() inside a macOS bundle: ".../X.app/Contents/Resources/" (or MacOS/); the folder holding X.app */
    const char *a = exe_dir ? strstr(exe_dir, ".app/Contents/") : NULL, *s;
    if (!a) return 0;
    for (s = a; s > exe_dir && s[-1] != '/'; s--) {}
    if (s - exe_dir <= 1) snprintf(out, n, "%s", s > exe_dir ? "/" : ".");   /* "/X.app/..." or a relative "X.app/..." */
    else snprintf(out, n, "%.*s", (int)(s - exe_dir - 1), exe_dir);
    return 1;
}

int portcfg_translocated(const char *exe_dir) { return exe_dir && strstr(exe_dir, "/AppTranslocation/") != NULL; }

int portcfg_game_in(const char *dir, char *out, size_t n)
{
    char p[PORTCFG_PATH + 16];
    const char *g = NULL;
    char *r;
    if (portcfg_is_game_dir(dir)) g = dir;
    else { snprintf(p, sizeof p, "%s/%s", dir, app_game); if (portcfg_is_game_dir(p)) g = p; }
    if (!g) return 0;
    r = realpath(g, NULL);
    snprintf(out, n, "%s", r ? r : g);
    free(r);
    return 1;
}

int portcfg_resolve(portcfg *c, const char *exe_dir, const char *hint)
{
    char p[PORTCFG_PATH * 2];
    const char *home = getenv("HOME");
#ifdef _WIN32
    if (!home || !home[0]) home = getenv("USERPROFILE");   /* %USERPROFILE%\GBL-game */
#endif
    if (hint && portcfg_is_game_dir(hint)) {
        char *absolute = realpath(hint, NULL);
        snprintf(c->game, sizeof c->game, "%s", absolute ? absolute : hint);
        free(absolute);
    }
    if (!c->game[0] && !c->install[0]) {   /* look for it */
        char cand[8][PORTCFG_PATH], app[PORTCFG_PATH];
        int i, k = 0;
        snprintf(cand[k++], PORTCFG_PATH, ".");
        snprintf(cand[k++], PORTCFG_PATH, "%s%s", exe_dir ? exe_dir : "", app_game);
        snprintf(cand[k++], PORTCFG_PATH, "%s../%s", exe_dir ? exe_dir : "", app_game);
        if (portcfg_app_folder(exe_dir, app, sizeof app)) {   /* in a macOS bundle: next to the .app, not inside it */
            snprintf(cand[k++], PORTCFG_PATH, "%s/%s", app, app_game);
            snprintf(cand[k++], PORTCFG_PATH, "%s/../%s", app, app_game);
        }
        snprintf(cand[k++], PORTCFG_PATH, "%s/%s", home ? home : ".", app_game);
        snprintf(cand[k++], PORTCFG_PATH, "%s", exe_dir ? exe_dir : ".");
        if (portcfg_app_folder(exe_dir, app, sizeof app)) snprintf(cand[k++], PORTCFG_PATH, "%s", app);
        for (i = 0; i < k && !c->game[0]; i++)
            if (portcfg_is_game_dir(cand[i])) {
                char *r = realpath(cand[i], NULL);
                snprintf(c->game, sizeof c->game, "%s", r ? r : cand[i]);
                free(r);
            }
    }
    if (c->game[0]) {   /* the folder's parts, unless overridden */
        /* (each in any letter case: a folder copied from Windows may hold "Install", "CD", "Music") */
        int have = dir_ci(c->game, "install", p, sizeof p);
        if (!c->install[0]) snprintf(c->install, sizeof c->install, "%s", have ? p : c->game);   /* a plain install is its own */
        if (dir_ci(c->game, "cd", p, sizeof p) && !c->cd[0]) snprintf(c->cd, sizeof c->cd, "%s", p);
        if (dir_ci(c->game, "music", p, sizeof p) && !c->music[0]) snprintf(c->music, sizeof c->music, "%s", p);
        if (dir_ci(c->game, "titanium", p, sizeof p) && !c->titanium[0]) snprintf(c->titanium, sizeof c->titanium, "%s", p);   /* the Titanium edition's 16-bit files */
    }
    /* the DOS archive: the install's, else the disc's */
    if (!c->models[0] && c->install[0]) {
        if (!find_ci(c->install, "MW2.PRJ", c->models, sizeof c->models) && c->cd[0]) {
            dir_ci(c->cd, app_cddata, p, sizeof p);
            if (!find_ci(p, "MW2.PRJ", c->models, sizeof c->models)) find_ci(c->cd, "MW2.PRJ", c->models, sizeof c->models);
        }
    }
    if (!c->textures[0]) snprintf(c->textures, sizeof c->textures, "%s", c->models);
    (void)errno;
    return c->install[0] ? 0 : -1;
}

const char *const PORTCFG_ED_NAME[PORTCFG_ED_COUNT] = {"enhanced", "dos"};
const char *const PORTCFG_TX_NAME[PORTCFG_TX_COUNT] = {"original", "titanium"};
const char *const PORTCFG_GBL_NAME[PORTCFG_GBL_COUNT] = {"dos", "enhanced", "titanium"};
const char *const PORTCFG_VID_NAME[PORTCFG_VID_COUNT] = {"original", "smooth", "scanlines", "crt", "crt_curved"};
const char *const PORTCFG_FIT_NAME[PORTCFG_FIT_COUNT] = {"4:3", "fill", "stretch"};

static void cp(char *dst, const char *src) { snprintf(dst, PORTCFG_PATH, "%s", src ? src : ""); }

int portcfg_edition(const portcfg *c, int ed, char *models, char *textures, char *kind, char *sky, char *fog)
{
    char a[PORTCFG_PATH * 2], b[PORTCFG_PATH * 2], t[PORTCFG_PATH];
    cp(models, c->models); cp(textures, c->textures); cp(kind, "dos"); cp(sky, ""); cp(fog, "");
    if (ed != PORTCFG_ED_ENHANCED && ed != PORTCFG_ED_DOS) return -1;
    if (c->models[0]) {
        if (!is_file(c->models)) return -1;
        cp(a, c->models);
    } else if (!find_ci(c->install, "MW2.PRJ", a, sizeof a)) {   /* the DOS archive (the install's, else the disc's) */
        dir_ci(c->cd, app_cddata, b, sizeof b);
        if (!c->cd[0] || (!find_ci(b, "MW2.PRJ", a, sizeof a) && !find_ci(c->cd, "MW2.PRJ", a, sizeof a))) return -1;
    }
    cp(models, a); cp(textures, a);
    /* ENHANCED: the DOS archive drawn in true colour, the Titanium fog */
    if (ed == PORTCFG_ED_ENHANCED && portcfg_titanium(c, NULL, t) == 0 && t[0]) cp(fog, t);
    return 0;
}

int portcfg_titanium(const portcfg *c, char *prj, char *sky)
{
    char a[PORTCFG_PATH], b[PORTCFG_PATH];
    if (!c->titanium[0] || !find_ci(c->titanium, "MW2.PRJ", a, sizeof a)) return -1;
    if (!find_ci(c->titanium, "SKYGND.PAR", b, sizeof b)) b[0] = 0;
    if (prj) cp(prj, a);
    if (sky) cp(sky, b);
    return 0;
}

int portcfg_texset_ok(const portcfg *c, int renderer, int texset)
{
    if (texset == PORTCFG_TX_ORIGINAL) return 1;
    return texset == PORTCFG_TX_TITANIUM && renderer != PORTCFG_ED_DOS && portcfg_titanium(c, NULL, NULL) == 0;
}

int portcfg_look(const portcfg *c, int renderer, int texset, char *models, char *textures, char *kind, char *sky, char *fog)
{
    char a[PORTCFG_PATH];
    if (portcfg_edition(c, renderer, models, textures, kind, sky, fog) != 0 || !portcfg_texset_ok(c, renderer, texset)) return -1;
    if (texset == PORTCFG_TX_TITANIUM) {   /* the Titanium sky file (its sky dome, ground, fog colours and depths) */
        char t[PORTCFG_PATH];
        if (portcfg_titanium(c, t, a) != 0 || !models[0]) return -1;
        cp(sky, a); cp(fog, "");
        /* the models argument stays the DOS archive (the sim's data: missions, MEKs, AI); the Titanium archive is the
         * textures archive (and glview opens it beside as the models' archive, c3d_ti) */
        cp(textures, t); cp(kind, "titanium");
    }
    return 0;
}

int portcfg_gbl_look(const portcfg *c)
{
    if (c->renderer == PORTCFG_ED_DOS) return PORTCFG_GBL_DOS;
    return c->texset == PORTCFG_TX_TITANIUM ? PORTCFG_GBL_TITANIUM : PORTCFG_GBL_ENHANCED;
}
void portcfg_gbl_set_look(portcfg *c, int look)
{
    c->renderer = look == PORTCFG_GBL_DOS ? PORTCFG_ED_DOS : PORTCFG_ED_ENHANCED;
    c->texset = look == PORTCFG_GBL_TITANIUM ? PORTCFG_TX_TITANIUM : PORTCFG_TX_ORIGINAL;
}
int portcfg_gbl_look_ok(const portcfg *c, int look)
{
    if (look == PORTCFG_GBL_TITANIUM) return portcfg_titanium(c, NULL, NULL) == 0;
    return look == PORTCFG_GBL_DOS || look == PORTCFG_GBL_ENHANCED;
}
int portcfg_gbl_next(const portcfg *c, int look)
{
    int k, n = look;
    for (k = 0; k < PORTCFG_GBL_COUNT; k++) {
        n = (n + 1) % PORTCFG_GBL_COUNT;
        if (portcfg_gbl_look_ok(c, n)) return n;
    }
    return PORTCFG_GBL_DOS;
}
