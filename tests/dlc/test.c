/* Which lines of the mount table are a game's DLC. Most lines are as the
   console listed them on FW 14.42 with Call of Duty: Infinite Warfare
   (CUSA05283) running, whose DLC carry the title id CUSA05282.
   Run by "make -C tests/dlc". */
#include <stdio.h>
#include <string.h>
#include "dlc_mount.h"

static int failed;

static void check(const char *game, const char *from, const char *on, const char *want)
{
    const char *got = dlc_of_mount(game, from, on);
    if (got == want || (got && want && !strcmp(got, want))) return;
    printf("FAIL %s: %s on %s gave %s, not %s\n", game, from, on, got ? got : "nothing", want ? want : "nothing");
    failed++;
}

int main(void)
{
    static const char *const iw[] = {
        "EP0002-CUSA05282_00-CODIWTHEDLC40001-ac", "EP0002-CUSA05282_00-CODIWTHEDLC20001-ac",
        "EP0002-CUSA05282_00-CODIWDAYONEMPMAP-ac", "EP0002-CUSA05282_00-CODIWTHEDLC30001-ac",
        "EP0002-CUSA05282_00-CODIWTHEDLC10001-ac",
    };
    char from[160], on[96];
    for (int i = 0; i < 5; i++) {
        snprintf(from, sizeof(from), "/mnt/sandbox/pfsmnt/%s", iw[i]);
        snprintf(on, sizeof(on), "/mnt/sandbox/CUSA05283_000/addcont%d", i);
        check("CUSA05283", from, on, iw[i]);
        /* nor are they another game's */
        check("CUSA05282", from, on, NULL);
        check("CUSA05284", from, on, NULL);
    }

    /* the rest of the game's own lines */
    static const char *const rest[][2] = {
        {"/dev/lvd2", "/mnt/sandbox/pfsmnt/CUSA05283-app0"},
        {"/dev/lvd1", "/mnt/sandbox/pfsmnt/CUSA05283-app0-nest"},
        {"/mnt/sandbox/pfsmnt/CUSA05283-app0", "/mnt/sandbox/CUSA05283_000/app0"},
        {"<above>:/mnt/sandbox/pfsmnt/CUSA05283-patch0", "/mnt/sandbox/CUSA05283_000/app0"},
        {"/mnt/sandbox/CUSA05283_000/app0", "/mnt/sandbox/pfsmnt/CUSA05283-app0-patch0-union"},
        {"/mnt/sandbox/download/CUSA05283", "/mnt/sandbox/CUSA05283_000/download0"},
        {"/app_temp0/CUSA05283", "/mnt/sandbox/CUSA05283_000/temp0"},
        /* a system app's sandbox gets the game too, but no DLC is taken from there */
        {"/mnt/sandbox/pfsmnt/CUSA05283-app0-patch0-union", "/mnt/sandbox/NPXS40093_002/parent/app0"},
        {"/mnt/sandbox/pfsmnt/EP0002-CUSA05282_00-CODIWTHEDLC40001-ac", "/mnt/sandbox/NPXS40093_002/addcont0"},
    };
    for (size_t i = 0; i < sizeof(rest) / sizeof(rest[0]); i++) check("CUSA05283", rest[i][0], rest[i][1], NULL);

    /* a DLC of the game's own title id, mounted below pfsmnt, as on FW 12.00 */
    check("PPSA01341", "/dev/lvd6", "/mnt/sandbox/pfsmnt/EP9000-PPSA01341_00-HFWBURNINGSHORE-ac",
          "EP9000-PPSA01341_00-HFWBURNINGSHORE-ac");
    check("PPSA01341", "/dev/lvd7", "/mnt/sandbox/pfsmnt/EP9000-PPSA01341_00-HFWBURNINGSHORE-ac-nest", NULL);
    check("PPSA01342", "/dev/lvd6", "/mnt/sandbox/pfsmnt/EP9000-PPSA01341_00-HFWBURNINGSHORE-ac", NULL);
    /* in the sandbox, but not from pfsmnt, not a DLC, a twin, or not as addcont */
    check("CUSA05283", "/user/addcont/CUSA05282/CODIWTHEDLC10001", "/mnt/sandbox/CUSA05283_000/addcont0", NULL);
    check("CUSA05283", "/mnt/sandbox/pfsmnt/CUSA05282-app0", "/mnt/sandbox/CUSA05283_000/addcont0", NULL);
    check("CUSA05283", "/mnt/sandbox/pfsmnt/EP0002-CUSA05282_00-CODIWTHEDLC10001-ac-nest", "/mnt/sandbox/CUSA05283_000/addcont0", NULL);
    check("CUSA05283", "/mnt/sandbox/pfsmnt/EP0002-CUSA05282_00-CODIWTHEDLC10001-ac", "/mnt/sandbox/CUSA05283_000/temp0", NULL);
    check("CUSA05283", "/mnt/sandbox/pfsmnt/x/EP0002-CUSA05282_00-CODIWTHEDLC10001-ac", "/mnt/sandbox/CUSA05283_000/addcont0", NULL);

    /* what the page picks: labels, ten a list, or a whole name */
    const char *name = "UP0031-CUSA03133_00-DLC0000000000125-ac", *got[130];
    static const struct { const char *pick; int is; } picks[] = {
        {"DLC0000000000125", 1}, {"UP0031-CUSA03133_00-DLC0000000000125-ac", 1},
        {"DLC000000000012", 0}, {"DLC0000000000126", 0}, {"", 0}, {"125", 0},
    };
    for (size_t k = 0; k < sizeof(picks) / sizeof(picks[0]); k++)
        if (dlc_is_picked(name, picks[k].pick) != picks[k].is) { printf("FAIL pick \"%s\"\n", picks[k].pick); failed++; }
    char lists[13][192];
    int n = 0;
    for (int l = 0; l < 13; l++) {
        size_t at = 0;
        lists[l][0] = '\0';
        for (int k = l * 10; k < l * 10 + 10 && k < 128; k++)
            at += (size_t)snprintf(lists[l] + at, sizeof(lists[l]) - at, "%sDLC%013d", k % 10 ? "." : "", k);
        n = dlc_split_picks(lists[l], got, n, 128);
    }
    if (n != 128 || strcmp(got[0], "DLC0000000000000") || strcmp(got[127], "DLC0000000000127")) { printf("FAIL 128 picks: %d\n", n); failed++; }
    char one[] = "A", odd[] = ".A..B.";
    if (dlc_split_picks(one, got, 128, 128) != -1) { puts("FAIL one pick too many"); failed++; }
    if (dlc_split_picks(odd, got, 0, 128) != 2 || strcmp(got[1], "B")) { puts("FAIL odd dots"); failed++; }

    printf(failed ? "%d failed\n" : "all good\n", failed);
    return failed != 0;
}
