#ifndef PD2ADDONS_CRAFT_H
#define PD2ADDONS_CRAFT_H

#include <windows.h>

/* What the item menu (item_menu.c, the client) and the craft (craft.c, the server) say to each
   other. Offline both run in this process, so the server's answers are plain memory: the client
   asks with a packet — which puts the question on the server's thread, where the units may be
   read — and reads what came back on a later frame. */

#define CRAFT_ACTIONS 14         /* 1..7 the recipe families, 8 corruption, 9 selling, 10 favourite,
                                    11 sockets on a clean base, 12 runewords, 13 the shared stash,
                                    14 a jewel into a fragment */
#define CRAFT_ACTION_CORRUPT 8
#define CRAFT_ACTION_SELL 9
#define CRAFT_ACTION_FAVORITE 10
#define CRAFT_ACTION_SOCKET 11
#define CRAFT_ACTION_RUNEWORD 12 /* never sent: the menu opens its list of runewords (runeword_info) */
#define CRAFT_ACTION_STASH 13    /* onto a page of the shared stash (shared_stash.c) */
#define CRAFT_ACTION_FRAGMENT 14 /* a magic or rare jewel into a Jewel Fragment; the key comes back */
#define CRAFT_FAVORITE_QUERY 0x20 /* not a menu line: "is the hovered item a favourite" (favorites.c) */
#define CRAFT_STASH_DONE 0x21     /* not a menu line: the last step of a shared-stash move (shared_stash.c) */

#define CRAFT_GIVE 0x22           /* not a menu line: there is an item in give.txt (give.c) */
#define CRAFT_GIVE_WEAR 0x23      /* and it is to be put on */

typedef struct {
    DWORD code;                  /* the ingredient's item code ("r10 ", "jewf", ...) */
    int have;                    /* how many there are to take: material tab and items together */
} craft_need;

typedef struct {
    int action;                  /* 1..8 */
    char family[16];             /* "blood" ... "corrupt" */
    int needs;
    craft_need need[3];
    BOOL possible;
    char why[48];                /* when not possible: what stops it */
    char effect[96];             /* what it is sure to add, short ("PDR 4-6%, ED 50-75%") */
} craft_option;

typedef struct {
    LONG seq;                    /* changes with every answer */
    DWORD item_id;
    int quality;                 /* ItemData +0: 4 magic, 6 rare, 8 crafted ... */
    int count;
    craft_option option[CRAFT_ACTIONS];
    char problem[96];            /* when nothing at all can be done right now */
} craft_info;

/* The runewords a socketed base takes, answered with the same query as craft_info. */
#define RUNEWORDS_MAX 128

typedef struct {
    WORD record;                 /* its RunesTxt row: what craft_runeword asks for */
    BYTE runes;                  /* how many: the base's sockets */
    BYTE filled;                 /* of those, already in the base: the first ones, in order */
    BYTE missing;                /* bit i: rune i is not to be had */
    BOOL possible;
    DWORD rune[6];               /* item codes, in order ("r07 ") */
    WORD have[6];                /* how many of rune i there are: material tab and loose ones */
    wchar_t name[32];
    char why[40];                /* when not possible: "missing Ber", "ladder only" */
} runeword_option;

typedef struct {
    LONG seq;                    /* changes with every answer */
    DWORD item_id;
    int count;                   /* listed */
    int makeable;
    int sockets;
    BOOL cut;                    /* more than RUNEWORDS_MAX fit */
    char problem[64];            /* what stops every one of them right now ("put down ...") */
    runeword_option option[RUNEWORDS_MAX];
} runeword_info;

BOOL craft_ready(void);
void craft_query(DWORD item_id);
void craft_request(DWORD item_id, int action);
BOOL craft_info_get(craft_info *out);
BOOL craft_runewords_get(runeword_info *out);
/* Make the runeword of that RunesTxt row in the item: the runes come out of the material tab. */
void craft_runeword(DWORD item_id, int record);
/* "Tal" for the rune "r07 ", NULL for anything else. */
const char *craft_rune_name(DWORD code);
/* The last craft's outcome, for a line on screen: FALSE when there is none newer than `seen`. */
BOOL craft_status_get(LONG *seen, char *out, size_t size);
/* A sale away from a vendor happened since `seen`: the client plays the vendor's sale sound,
   which at a vendor comes with the trade packet that no sale away from one has. */
BOOL craft_sale_sound_get(LONG *seen);
/* The button packet with any action, and an item's base code: for favorites.c. */
void craft_send(DWORD item_id, int action);
/* Any packet, from the client, as the game sends its own (D2Net #10024). */
void craft_send_packet(const BYTE *pkt, DWORD len);
/* A line on screen, as a craft's outcome is shown: from any thread. */
void craft_say(const char *text);
void craft_code_text(BYTE *item, char out[5]);

/* shared_stash.c, on the server thread: the menu's line for an item in the inventory (FALSE for
   any other item); the move's first step, and its last, which writes what came of it into `said`
   (empty when there is nothing to say). The steps between are the client's (item_menu.c calls
   shared_stash_client_tick every frame). */
BOOL shared_stash_option(BYTE *player, BYTE *item, craft_option *o);
void shared_stash_begin(void *game, BYTE *player, BYTE *item, char *said, size_t n);
void shared_stash_finish(void *game, BYTE *player, BYTE *item, DWORD id, char *said, size_t n);
void shared_stash_client_tick(void);
BOOL shared_stash_install(void);

/* give.c, on the server thread; the tick on the client's, every frame. */
void give_on_server(void *game, BYTE *player);
void give_wear_on_server(void *game, BYTE *player, DWORD id);
void give_client_tick(void);
#define GIVE_LINES 6
#define GIVE_LINE  112
int give_lines(const char **out);     /* what moved where, for item_menu.c to draw; 0 most of the time */
BOOL craft_remove_item(void *game, BYTE *player, BYTE *item);
BOOL give_install(void);

/* favorites.c */
BOOL favorites_is(BYTE *item);
BOOL favorites_toggle(BYTE *item);
void favorites_answer(BYTE *item, DWORD id);
void favorites_hover(DWORD id);
BOOL favorites_install(void);

#endif
