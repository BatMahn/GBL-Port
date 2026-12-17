/* test_gamefolder: finding the game folder (portcfg.c) - next to a macOS .app bundle, App Translocation, a chosen
 * folder (the game folder or the folder holding GBL-game/). Builds its own fake layout:
 *   ./test_gamefolder [BASE]   (default /tmp/test_gamefolder_<pid>; removed at the end) */
#include "portcfg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void mk(const char *base, const char *rel)
{
    char p[PORTCFG_PATH], *q;
    snprintf(p, sizeof p, "%s/%s", base, rel);
    for (q = p + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(p, 0755); *q = '/'; }
    mkdir(p, 0755);
}
static void fixture_file(const char *base, const char *rel)
{
    char p[PORTCFG_PATH];
    snprintf(p, sizeof p, "%s/%s", base, rel);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL, "create fixture %s", p);
    if (f) fclose(f);
}
static int found(const char *exe_dir, const char *want)
{
    portcfg c;
    portcfg_defaults(&c);
    if (portcfg_resolve(&c, exe_dir, NULL) != 0) return want == NULL;
    if (!want) { printf("  (found %s)\n", c.game); return 0; }
    if (strcmp(c.game, want) != 0) { printf("  (found %s, wanted %s)\n", c.game, want); return 0; }
    return 1;
}

int main(int argc, char **argv)
{
    char base[512], b[PORTCFG_PATH], e[PORTCFG_PATH], w[PORTCFG_PATH], out[PORTCFG_PATH];
    if (argc > 1) snprintf(base, sizeof base, "%s", argv[1]);
    else snprintf(base, sizeof base, "/tmp/test_gamefolder_%d", (int)getpid());
    mk(base, "home");
    mk(base, "elsewhere");
    snprintf(b, sizeof b, "%s/home", base);
    setenv("HOME", b, 1);   /* no ~/GBL-game */
    snprintf(b, sizeof b, "%s/elsewhere", base);
    if (chdir(b) != 0) return 1;   /* not the current folder either (a double-clicked app's is "/") */

    {
        portcfg cfg;
        snprintf(out, sizeof out, "%s/settings.cfg", base);
        setenv("MW2_CONFIG", out, 1);
        CHECK(portcfg_load(NULL, &cfg) == -1 && cfg.vsync == 1 && cfg.mission_log == 0,
              "VSync on and mission logging off by default");
        CHECK(cfg.speed == 1.0f, "fresh settings use the original DOS clock rate");
        cfg.vsync = 0;
        cfg.mission_log = 1;
        cfg.speed = 0.85f;
        CHECK(portcfg_save(NULL, &cfg) == 0 && portcfg_load(NULL, &cfg) == 0 &&
              cfg.vsync == 0 && cfg.mission_log == 1, "mission graphics settings round-trip");
        CHECK(cfg.speed == 0.85f, "explicit mission clock multiplier survives saving settings");
        strcpy(cfg.game, "/games/GBL-game");
        strcpy(cfg.install, "/saves/GBL");
        strcpy(cfg.cd, "/media/discs/GBL.iso");
        strcpy(cfg.music, "/media/music/GBL");
        strcpy(cfg.models, "/games/GBL-stock.prj");
        strcpy(cfg.titanium, "/games/GBL-Titanium");
        CHECK(portcfg_save(NULL, &cfg) == 0 && portcfg_load(NULL, &cfg) == 0 &&
              strcmp(cfg.game, "/games/GBL-game") == 0 && strcmp(cfg.install, "/saves/GBL") == 0 &&
              strcmp(cfg.cd, "/media/discs/GBL.iso") == 0 && strcmp(cfg.music, "/media/music/GBL") == 0 &&
              strcmp(cfg.models, "/games/GBL-stock.prj") == 0 &&
              strcmp(cfg.titanium, "/games/GBL-Titanium") == 0, "explicit paths survive saving a game folder");
        unsetenv("MW2_CONFIG");
    }

    /* the bundle's folder */
    CHECK(portcfg_app_folder("/tmp/x/Some.app/Contents/Resources/", out, sizeof out) && strcmp(out, "/tmp/x") == 0, "Resources -> /tmp/x (%s)", out);
    CHECK(portcfg_app_folder("/tmp/x/MechWarrior 2.app/Contents/MacOS/", out, sizeof out) && strcmp(out, "/tmp/x") == 0, "MacOS, a name with a space (%s)", out);
    CHECK(portcfg_app_folder("/Some.app/Contents/Resources/", out, sizeof out) && strcmp(out, "/") == 0, "at the root (%s)", out);
    CHECK(portcfg_app_folder("Some.app/Contents/Resources/", out, sizeof out) && strcmp(out, ".") == 0, "relative (%s)", out);
    CHECK(!portcfg_app_folder("/usr/local/bin/", out, sizeof out) && !portcfg_app_folder(NULL, out, sizeof out), "not a bundle");
    CHECK(!portcfg_app_folder("/tmp/x/my.apps/Contents/", out, sizeof out), "\".apps\" is not a bundle");
    CHECK(portcfg_translocated("/private/var/folders/ab/cd/T/AppTranslocation/1F2E-33/d/MechWarrior 2.app/Contents/Resources/"),
          "App Translocation detected");
    CHECK(!portcfg_translocated("/Applications/MechWarrior 2.app/Contents/Resources/") && !portcfg_translocated(NULL), "not translocated");

    /* <base>/Some.app/Contents/Resources + <base>/GBL-game: found next to the .app */
    mk(base, "Some.app/Contents/Resources");
    mk(base, "Some.app/Contents/MacOS");
    snprintf(e, sizeof e, "%s/Some.app/Contents/Resources/", base);
    CHECK(found(e, NULL), "an empty layout: nothing found");
    mk(base, "GBL-game/install");
    mk(base, "GBL-game/CD/Gbl");
    CHECK(found(e, NULL), "empty install and CD directories are not game data");
    fixture_file(base, "GBL-game/CD/Gbl/Database.Mw2");
    CHECK(found(e, NULL), "the game needs a model archive as well as the shell database");
    fixture_file(base, "GBL-game/CD/Gbl/Mw2.Prj");
    snprintf(w, sizeof w, "%s/GBL-game", base);
    { char *r = realpath(w, NULL); snprintf(w, sizeof w, "%s", r ? r : ""); free(r); }
    CHECK(found(e, w), "Resources/: GBL-game next to the .app");
    snprintf(e, sizeof e, "%s/Some.app/Contents/MacOS/", base);
    CHECK(found(e, w), "MacOS/: GBL-game next to the .app");
    snprintf(e, sizeof e, "%s/bin/", base);
    CHECK(found(e, NULL), "a plain executable folder elsewhere: not found");
    /* one level up: <base>/Apps/Some.app with <base>/GBL-game */
    mk(base, "Apps/Some.app/Contents/Resources");
    snprintf(e, sizeof e, "%s/Apps/Some.app/Contents/Resources/", base);
    CHECK(found(e, w), "GBL-game one level above the .app's folder");
    /* the .app inside the game folder itself: <base>/GBL-game/Some.app */
    mk(base, "GBL-game/Some.app/Contents/Resources");
    snprintf(e, sizeof e, "%s/GBL-game/Some.app/Contents/Resources/", base);
    CHECK(found(e, w), "the .app inside the game folder");

    /* a chosen folder: the game folder, or the folder holding GBL-game/, else refused */
    CHECK(portcfg_game_in(base, out, sizeof out) && strcmp(out, w) == 0, "the parent of GBL-game accepted (%s)", out);
    snprintf(b, sizeof b, "%s/GBL-game", base);
    CHECK(portcfg_game_in(b, out, sizeof out) && strcmp(out, w) == 0, "GBL-game itself accepted (%s)", out);
    snprintf(b, sizeof b, "%s/elsewhere", base);
    CHECK(!portcfg_game_in(b, out, sizeof out), "a folder without the game refused");
    snprintf(b, sizeof b, "%s/gone", base);
    CHECK(!portcfg_game_in(b, out, sizeof out), "a missing folder refused");
    mk(base, "plain-dos-install");
    fixture_file(base, "plain-dos-install/DATABASE.MW2");
    fixture_file(base, "plain-dos-install/MW2.PRJ");
    snprintf(b, sizeof b, "%s/plain-dos-install", base);
    CHECK(portcfg_is_game_dir(b), "an installed DOS game needs no separate CD directory");
    {
        portcfg cfg;
        char models[PORTCFG_PATH], textures[PORTCFG_PATH], kind[PORTCFG_PATH];
        char sky[PORTCFG_PATH], fog[PORTCFG_PATH];
        portcfg_defaults(&cfg);
        snprintf(cfg.install, sizeof cfg.install, "%s", b);
        fixture_file(base, "GBL-custom.prj");
        snprintf(cfg.models, sizeof cfg.models, "%s/GBL-custom.prj", base);
        CHECK(portcfg_edition(&cfg, PORTCFG_ED_DOS, models, textures, kind, sky, fog) == 0 &&
              strcmp(models, cfg.models) == 0 && strcmp(textures, cfg.models) == 0,
              "the DOS look uses the configured archive before the install's archive");
    }

    if (argc <= 1) { char cmd[600]; if (chdir("/") == 0) { snprintf(cmd, sizeof cmd, "rm -rf '%s'", base); if (system(cmd) != 0) printf("(could not remove %s)\n", base); } }
    printf("test_gamefolder: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
