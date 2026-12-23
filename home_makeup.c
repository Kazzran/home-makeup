#include <vise.h>
#include "item_names.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Home Makeup & Hair (.asi) v1.3.2
 *
 * 1. Makeup at Home:
 *    - Converts Lucia's Home Mirror "Freshen Up -> Makeup" (catalog 0xF5244559,
 *      set 0x114C7BD5) into two native submenus matching the Salon:
 *        - Styles (0x77101E3F metadata): Home's 3 defaults + unlocked Salon styles.
 *        - Magazine Styles (0x6EA386E6): dynamically unlocked via UNLOCK_IS_UNLOCKED.
 *    - Grants Magazine Styles and unlocked Salon Styles the native Home Free
 *      acquire cost (0x3B79583B) while scaling Salon prices (0xC96FEC6B) in
 *      earned mode (default: 300% to buy/unlock permanently, 50% convenience
 *      fee to reapply an already-owned style at a salon).
 *
 * 2. Hairstyles at Home (Lucia; hair coloring remains Salon-exclusive):
 *    - Expands Lucia's Home Mirror Hair list (catalog 0xF5244559, set 0x30EB82C6)
 *      with Salon hairstyles unlocked in earned mode (or all in all mode), using
 *      the same buy-once-keep-forever pricing (default: 300% unowned, 50% owned).
 *
 * 3. Sink "Freshen up" Makeup Refresh:
 *    - Intercepts sink makeup removal across both the ped/outfit collection layer
 *      (0x02777040 / 0x03E8F170 / 0x03E8F110) and Lucia's inventory (0x0114A5A0 +
 *      0x00DAAC10), preserving her worn makeup and resetting degradation back to
 *      Stage 0 (0x44E21C90 = freshly applied) while letting dirt, blood, sweat,
 *      and wetness wash off normally.
 */

typedef struct rage_native_ctx {
    uint64_t *args;      /* +0x00 */
    uint64_t *ret;       /* +0x08 */
    int32_t   arg_count; /* +0x10 */
} rage_native_ctx_t;

typedef struct item_set_node {
    uint32_t               hash;        /* +0x00 */
    uint32_t               label_hash;  /* +0x04 */
    uint8_t                pad0[0x10];  /* +0x08 */
    struct item_set_node **children;    /* +0x18 */
    uint16_t               child_count; /* +0x20 */
    uint16_t               child_cap;   /* +0x22 */
    uint8_t                pad1[0x04];  /* +0x24 */
    uint8_t               *entries;     /* +0x28 */
    uint16_t               entry_count; /* +0x30 */
    uint16_t               entry_cap;   /* +0x32 */
} item_set_node_t;

typedef struct cost_backup {
    uint8_t *rec;
    uint8_t *orig_costs;
    uint16_t orig_count;
    uint16_t orig_cap;
} cost_backup_t;

typedef struct unlockable_item {
    uint32_t hash;
    uint8_t  catalog_entry[24];
    uint8_t *cost_rec;
    uint8_t *orig_costs;
    uint16_t orig_count;
    uint16_t orig_cap;
    uint32_t base_price;
    uint32_t curr_hash;
    uint32_t cost_slot;
    uint32_t curr_slot;
    int      has_salon_cost;
    int      owned;
} unlockable_item_t;

typedef enum salon_mode {
    SALON_MODE_OFF    = 0,
    SALON_MODE_EARNED = 1,
    SALON_MODE_ALL    = 2
} salon_mode_t;

typedef void     (*native_handler_fn)(rage_native_ctx_t *ctx);
typedef void     (*remove_single_item_fn)(void *inv_obj, uint32_t *out_tx_id, const void *req_desc, uint8_t flag);
typedef uint8_t  (*exec_inv_tx_fn)(void *inv_obj, void *tx_req);
typedef uint8_t  (*remove_groom_item_fn)(uint32_t item_hash, uint32_t slot_guid);
typedef uint32_t (*inv_get_id_fn)(void *inv_obj);
typedef void    *(*get_coll_obj_fn)(uint32_t coll_handle);
typedef void    *(*get_item_meta_fn)(uint32_t zero, uint32_t item_hash);
typedef uint8_t  (*set_groom_state_fn)(const uint32_t pair[2], uint32_t slot_guid);
typedef uint32_t (*get_perschar_time_fn)(uint32_t perschar_hash);
typedef const char *(*ctext_get_fn)(void *out_ctx, uint32_t label_hash, uint8_t flag);
typedef uint8_t    *(*itemdb_lookup_fn)(void *mgr, uint32_t item_hash);

/* Target RVAs */
#define RVA_GET_ITEM_SET_ENTRIES    0x03E8DA00ull
#define RVA_UNLOCK_IS_UNLOCKED      0x044CB870ull
#define RVA_INV_GET_GUID            0x03E8A200ull
#define RVA_REMOVE_SINGLE_ITEM      0x0114A5A0ull
#define RVA_EXEC_INV_TX             0x00DAAC10ull
#define RVA_REMOVE_GROOM_ITEM       0x02777040ull
#define RVA_REM_OUTFIT_TAG          0x03E8F170ull
#define RVA_REM_OUTFIT_TAG_VAL      0x03E8F110ull
#define RVA_CTEXT_GET               0x0375D280ull
#define RVA_UNLOCK_IS_VISIBLE       0x044CB930ull
#define RVA_UNLOCK_IS_FLAG_SET      0x044CB810ull

#define LABEL_HAIR_TOO_SHORT        0x021D4F34u

#define RVA_CATALOG_MGR_PTR         0x0ABB8E50ull
#define RVA_ACQUIRE_COST_MGR_PTR    0x0ABB9AA8ull
#define RVA_INVALID_TX_ID           0x0AB3CD80ull
#define RVA_PERSCHAR_TABLE_PTR      0x078ABA10ull
#define RVA_PERSCHAR_TABLE_CNT      0x078ABA18ull
#define RVA_GET_COLL_OBJ            0x02772490ull
#define RVA_GET_ITEM_META           0x00065FB0ull
#define RVA_GET_ITEM_BUNDLE         0x03E479A0ull
#define RVA_SET_GROOM_ITEM_STATE    0x02777970ull
#define RVA_GET_PERSCHAR_TIME       0x027C2F60ull

/* Verified hashes */
#define CATALOG_HOME_MIRROR         0xF5244559u
#define CATALOG_SALON               0x1546FB62u
#define CATALOG_JASON_MIRROR        0xE993EC0Du
#define CATALOG_BARBER              0x50D3744Eu
#define SET_HOME_MAKEUP             0x114C7BD5u
#define SET_SALON_MAKEUP_STYLES     0x77101E3Fu
#define SET_HAIR_STYLES             0x30EB82C6u
#define SET_FACIAL_HAIR             0x509DE9C8u
#define SET_HAIR_NONE_NODE          0x7A9FF002u
#define COST_TYPE_HOME_FREE         0x3B79583Bu
#define COST_TYPE_SALON             0xC96FEC6Bu
#define CURRENCY_CASH               0x7C407083u

#define PERSCHAR_LUCIA              0xD058819Fu
#define INV_ID_LUCIA                0xC0000002u
#define INV_ID_JASON                0xC0000003u
#define SLOT_MAKEUP_INV             0xD1845892u
#define SLOT_HAIR_INV               0x68146FBFu
#define MAKEUP_CATEGORY_HASH        0xA9B16C2Eu
#define MAKEUP_STATE_FRESH          0x44E21C90u

#define KNOWN_HOME_MAKEUP_ITEM      0xEE5091B3u
#define KNOWN_MAGAZINE_MAKEUP_ITEM  0x6B2B262Au
#define KNOWN_SALON_MAKEUP_ITEM     0x6F7E211Cu

#define CATALOG_ENTRY_STRIDE        40u
#define ENTRY_STRIDE                24u
#define COST_REC_STRIDE             40u
#define COST_DEF_STRIDE             48u
#define PERSCHAR_REC_STRIDE         0x948u
#define MAX_MAG_ITEMS               64u
#define MAX_SALON_MAKEUP_ITEMS      128u
#define MAX_SALON_HAIR_ITEMS        128u
#define MAX_HOME_STYLE_ENTRIES      160u
#define MAX_HOME_HAIR_ENTRIES       160u
#define MAX_HAIR_SUBMENUS           16u
#define MAX_HAIR_SUB_ENTRIES        80u
#define MAX_ALL_MAKEUP_ITEMS        1024u
#define MAX_COSTS_PER_ITEM          8u
#define MAX_COST_SLOTS              512u
#define MAX_CURR_SLOTS              512u
#define MAX_PRELOADED_UNLOCKS       512u
#define MAX_HOME_CHILDREN           16u

typedef struct hair_submenu {
    item_set_node_t *src_node;
    item_set_node_t  node;
    uint8_t          entries_buf[MAX_HAIR_SUB_ENTRIES * ENTRY_STRIDE];
} hair_submenu_t;

typedef struct hair_category {
    const char       *cost_label;
    const char       *unlock_label;
    item_set_node_t  *home_node;
    item_set_node_t **orig_children;
    uint16_t          orig_child_count;
    uint16_t          orig_child_cap;
    uint8_t          *orig_entries;
    uint16_t          orig_entry_count;
    uint16_t          orig_entry_cap;
    uint32_t          submenu_count;
    hair_submenu_t    submenus[MAX_HAIR_SUBMENUS];
    item_set_node_t  *new_children[MAX_HAIR_SUBMENUS];
    uint32_t          item_count;
    unlockable_item_t items[MAX_SALON_HAIR_ITEMS];
} hair_category_t;

static const uint8_t EXP_PUSH3_SUB30[13] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89
};
static const uint8_t EXP_PUSH2_SUB28[13] = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE
};
static const uint8_t EXP_REMOVE_SINGLE[13] = {
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x68, 0x48, 0x89, 0xD6, 0x48
};
static const uint8_t EXP_EXEC_TX[13] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x01, 0x48, 0x89, 0xD7
};
static const uint8_t EXP_REMOVE_GROOM[13] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xCE, 0x48, 0x8D, 0x0D, 0x68
};
static const uint8_t EXP_CTEXT_GET[13] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x45, 0x31, 0xC9, 0x31, 0xF6, 0xE8
};

static struct {
    const vise_host_api_v1 *host;
    uint64_t game_base;
    vise_handle_t hooks[11];

    native_handler_fn     orig_set_entries;
    native_handler_fn     orig_unlock;
    native_handler_fn     orig_inv_get_guid;
    remove_single_item_fn orig_remove_single;
    exec_inv_tx_fn        orig_exec_tx;
    remove_groom_item_fn  orig_remove_groom;
    native_handler_fn     orig_rem_outfit_tag;
    native_handler_fn     orig_rem_outfit_tag_val;
    ctext_get_fn          orig_ctext_get;
    native_handler_fn     orig_unlock_visible;
    native_handler_fn     orig_unlock_flag;

    volatile ULONGLONG    hair_menu_until;

    CRITICAL_SECTION cs;
    FILE *log_file;
    char  plugin_dir[MAX_PATH];
    char  ini_path[MAX_PATH];
    char  unlock_path[MAX_PATH];

    /* Config (home-makeup.ini) */
    salon_mode_t cfg_makeup_mode;
    uint32_t     cfg_makeup_unlock_pct;
    uint32_t     cfg_makeup_reapply_pct;

    salon_mode_t cfg_hair_mode;
    uint32_t     cfg_hair_unlock_pct;
    uint32_t     cfg_hair_reapply_pct;

    volatile LONG patched;

    /* Home Mirror Makeup tree backup */
    item_set_node_t  *home_makeup_node;
    item_set_node_t **orig_home_children;
    uint16_t          orig_home_child_count;
    uint16_t          orig_home_child_cap;
    uint8_t          *orig_home_entries;
    uint16_t          orig_home_entry_count;
    uint16_t          orig_home_entry_cap;
    item_set_node_t   home_default_node;
    item_set_node_t  *new_home_children[MAX_HOME_CHILDREN];
    uint8_t           home_styles_buf[MAX_HOME_STYLE_ENTRIES * ENTRY_STRIDE];

    /* Home Mirror Hair / Facial Hair node backups & dynamic submenus */
    hair_category_t lucia_hair;
    hair_category_t jason_hair;
    hair_category_t jason_facial;

    /* Home Free cost template (0x3B79583B) */
    uint8_t home_cost_def[COST_DEF_STRIDE];
    int     has_home_cost_def;

    /* Magazine makeup items */
    item_set_node_t *mag_node;
    uint32_t         mag_count;
    uint32_t         mag_hashes[MAX_MAG_ITEMS];

    /* Unlockable Salon Makeup items */
    uint32_t          salon_makeup_count;
    unlockable_item_t salon_makeup[MAX_SALON_MAKEUP_ITEMS];

    uint32_t preloaded_unlock_count;
    uint32_t preloaded_unlocks[MAX_PRELOADED_UNLOCKS];

    /* Complete set of all makeup item hashes (home + salon + magazine + sub-layers) */
    uint32_t all_makeup_count;
    uint32_t all_makeup_hashes[MAX_ALL_MAKEUP_ITEMS];

    /* AcquireCost backups & private pools for clean shutdown restore */
    uint32_t      patched_cost_count;
    cost_backup_t cost_backups[MAX_COST_SLOTS];
    uint8_t       cost_pools[MAX_COST_SLOTS][MAX_COSTS_PER_ITEM * COST_DEF_STRIDE];

    uint32_t      curr_pool_count;
    uint32_t      curr_pools[MAX_CURR_SLOTS][2];

    volatile ULONGLONG block_fallback_until;
    volatile ULONGLONG mirror_menu_until;
    volatile ULONGLONG salon_menu_until;
    uint32_t           active_salon_cat;
} g;

static vise_str_view_t sview(const char *s)
{
    vise_str_view_t v = { s, strlen(s) };
    return v;
}

static void log_line(const char *msg)
{
    if (!g.log_file) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g.log_file, "%02u:%02u:%02u.%03u %s\n",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    fflush(g.log_file);
}

static void init_paths_and_log(void)
{
    char path[MAX_PATH] = {0};
    HMODULE self = NULL;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)&init_paths_and_log, &self)) {
        DWORD n = GetModuleFileNameA(self, path, MAX_PATH - 1);
        if (n > 0) {
            char *slash = strrchr(path, '\\');
            if (slash) {
                *(slash + 1) = '\0';
                strcpy_s(g.plugin_dir, sizeof(g.plugin_dir), path);
                snprintf(g.ini_path, sizeof(g.ini_path), "%shome-makeup.ini", g.plugin_dir);
                snprintf(g.unlock_path, sizeof(g.unlock_path), "%shome-makeup-unlocked.txt", g.plugin_dir);
                char log_path[MAX_PATH];
                snprintf(log_path, sizeof(log_path), "%shome-makeup.log", g.plugin_dir);
                g.log_file = fopen(log_path, "w");
            }
        }
    }
}

static char *trim_ws(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

static salon_mode_t parse_mode(const char *val)
{
    if (_stricmp(val, "off") == 0) return SALON_MODE_OFF;
    if (_stricmp(val, "all") == 0) return SALON_MODE_ALL;
    return SALON_MODE_EARNED;
}

static const char *mode_name(salon_mode_t m)
{
    if (m == SALON_MODE_OFF) return "off";
    if (m == SALON_MODE_ALL) return "all";
    return "earned";
}

static void load_or_create_config(void)
{
    g.cfg_makeup_mode        = SALON_MODE_EARNED;
    g.cfg_makeup_unlock_pct  = 300u;
    g.cfg_makeup_reapply_pct = 50u;

    g.cfg_hair_mode          = SALON_MODE_EARNED;
    g.cfg_hair_unlock_pct    = 300u;
    g.cfg_hair_reapply_pct   = 50u;

    if (!g.ini_path[0]) return;

    FILE *f = fopen(g.ini_path, "r");
    if (!f) {
        FILE *wf = fopen(g.ini_path, "w");
        if (wf) {
            fprintf(wf,
                    "; Home Makeup & Hair v1.3.2 configuration\n"
                    ";\n"
                    "; salon_styles (Makeup):\n"
                    ";   earned - Buy a makeup style at any salon to unlock it permanently at home\n"
                    ";   all    - Unlock all salon makeup styles at home immediately (vanilla salon prices)\n"
                    ";   off    - Vanilla home defaults + collected magazines only (vanilla salon prices)\n"
                    "salon_styles=earned\n"
                    "\n"
                    "; Salon makeup price percentage for UNOWNED styles in 'earned' mode (default: 300 = 3x)\n"
                    "salon_unlock_price_percent=300\n"
                    "\n"
                    "; Salon makeup price percentage for OWNED styles in 'earned' mode (default: 50 = 50%% convenience fee)\n"
                    "salon_reapply_price_percent=50\n"
                    "\n"
                    "; hair_styles (Lucia's hairstyles; hair coloring stays Salon-exclusive):\n"
                    ";   earned - Buy a hairstyle at any salon to unlock it permanently at home\n"
                    ";   all    - Unlock all salon hairstyles at home immediately (vanilla salon prices)\n"
                    ";   off    - Vanilla home hairstyles only (vanilla salon prices)\n"
                    "hair_styles=earned\n"
                    "\n"
                    "; Salon hairstyle price percentage for UNOWNED styles in 'earned' mode (default: 300 = 3x)\n"
                    "hair_unlock_price_percent=300\n"
                    "\n"
                    "; Salon hairstyle price percentage for OWNED styles in 'earned' mode (default: 50 = 50%% convenience fee)\n"
                    "hair_reapply_price_percent=50\n");
            fclose(wf);
        }
        return;
    }

    int saw_hair_key = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = trim_ws(line);
        if (*p == '\0' || *p == ';' || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_ws(p);
        char *val = trim_ws(eq + 1);
        if (_stricmp(key, "salon_styles") == 0) {
            g.cfg_makeup_mode = parse_mode(val);
        } else if (_stricmp(key, "salon_unlock_price_percent") == 0) {
            long v = strtol(val, NULL, 10);
            if (v >= 100 && v <= 1000) g.cfg_makeup_unlock_pct = (uint32_t)v;
        } else if (_stricmp(key, "salon_reapply_price_percent") == 0) {
            long v = strtol(val, NULL, 10);
            if (v >= 0 && v <= 500) g.cfg_makeup_reapply_pct = (uint32_t)v;
        } else if (_stricmp(key, "hair_styles") == 0) {
            saw_hair_key = 1;
            g.cfg_hair_mode = parse_mode(val);
        } else if (_stricmp(key, "hair_unlock_price_percent") == 0) {
            saw_hair_key = 1;
            long v = strtol(val, NULL, 10);
            if (v >= 100 && v <= 1000) g.cfg_hair_unlock_pct = (uint32_t)v;
        } else if (_stricmp(key, "hair_reapply_price_percent") == 0) {
            saw_hair_key = 1;
            long v = strtol(val, NULL, 10);
            if (v >= 0 && v <= 500) g.cfg_hair_reapply_pct = (uint32_t)v;
        }
    }
    fclose(f);

    if (!saw_hair_key) {
        FILE *af = fopen(g.ini_path, "a");
        if (af) {
            fprintf(af,
                    "\n"
                    "; hair_styles (Lucia's hairstyles; hair coloring stays Salon-exclusive):\n"
                    ";   earned - Buy a hairstyle at any salon to unlock it permanently at home\n"
                    ";   all    - Unlock all salon hairstyles at home immediately (vanilla salon prices)\n"
                    ";   off    - Vanilla home hairstyles only (vanilla salon prices)\n"
                    "hair_styles=earned\n"
                    "\n"
                    "; Salon hairstyle price percentage for UNOWNED styles in 'earned' mode (default: 300 = 3x)\n"
                    "hair_unlock_price_percent=300\n"
                    "\n"
                    "; Salon hairstyle price percentage for OWNED styles in 'earned' mode (default: 50 = 50%% convenience fee)\n"
                    "hair_reapply_price_percent=50\n");
            fclose(af);
        }
    }
}

static void load_unlocked_file(void)
{
    g.preloaded_unlock_count = 0;
    if (!g.unlock_path[0]) return;
    FILE *f = fopen(g.unlock_path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f) && g.preloaded_unlock_count < MAX_PRELOADED_UNLOCKS) {
        char *p = trim_ws(line);
        if (*p == '\0' || *p == ';' || *p == '#') continue;
        unsigned long h = strtoul(p, NULL, 16);
        if (h == 0) continue;
        int dup = 0;
        for (uint32_t i = 0; i < g.preloaded_unlock_count; ++i) {
            if (g.preloaded_unlocks[i] == (uint32_t)h) { dup = 1; break; }
        }
        if (!dup) g.preloaded_unlocks[g.preloaded_unlock_count++] = (uint32_t)h;
    }
    fclose(f);
}

static void save_unlocked_category(FILE *f, const unlockable_item_t *items, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (items[i].owned) {
            fprintf(f, "0x%08X\n", items[i].hash);
        }
    }
}

static void save_unlocked_file(void)
{
    if (!g.unlock_path[0]) return;
    FILE *f = fopen(g.unlock_path, "w");
    if (!f) return;
    fprintf(f, "# Unlocked Salon/Barber makeup, hair & facial hair styles for Home Mirror (one hex hash per line)\n");
    save_unlocked_category(f, g.salon_makeup, g.salon_makeup_count);
    save_unlocked_category(f, g.lucia_hair.items, g.lucia_hair.item_count);
    save_unlocked_category(f, g.jason_hair.items, g.jason_hair.item_count);
    save_unlocked_category(f, g.jason_facial.items, g.jason_facial.item_count);
    fclose(f);
}

static int is_preloaded_unlock(uint32_t h)
{
    for (uint32_t i = 0; i < g.preloaded_unlock_count; ++i) {
        if (g.preloaded_unlocks[i] == h) return 1;
    }
    return 0;
}

static uint32_t scale_price(uint32_t base_price, uint32_t pct)
{
    if (base_price == 0 || pct == 0) return 0;
    uint64_t v = ((uint64_t)base_price * (uint64_t)pct + 50ull) / 100ull;
    if (v == 0) v = 1;
    if (v > 999999ull) v = 999999ull;
    return (uint32_t)v;
}

static void add_makeup_hash(uint32_t h)
{
    if (h == 0) return;
    for (uint32_t j = 0; j < g.all_makeup_count; ++j) {
        if (g.all_makeup_hashes[j] == h) return;
    }
    if (g.all_makeup_count < MAX_ALL_MAKEUP_ITEMS) {
        g.all_makeup_hashes[g.all_makeup_count++] = h;
    }
}

static void register_makeup_entries(const uint8_t *entries, uint16_t count)
{
    if (!entries || count == 0) return;
    get_item_meta_fn fn_bundle = g.game_base
        ? (get_item_meta_fn)(uintptr_t)(g.game_base + RVA_GET_ITEM_BUNDLE)
        : NULL;

    for (uint16_t i = 0; i < count; ++i) {
        uint32_t h = 0;
        memcpy(&h, entries + (size_t)i * ENTRY_STRIDE, 4);
        if (h == 0) continue;
        add_makeup_hash(h);

        if (fn_bundle) {
            __try {
                const uint8_t *b = (const uint8_t *)fn_bundle(0, h);
                if (b) {
                    uint32_t sub_cnt = *(const uint32_t *)(b + 0x3C);
                    const uint32_t *subs = *(const uint32_t *const *)(b + 0x40);
                    if (subs && sub_cnt > 0 && sub_cnt <= 32) {
                        for (uint32_t k = 0; k < sub_cnt; ++k) {
                            add_makeup_hash(subs[k * 2]);
                        }
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
}

static int is_any_makeup_item(uint32_t item_hash)
{
    if (item_hash == 0) return 0;
    for (uint32_t i = 0; i < g.all_makeup_count; ++i) {
        if (g.all_makeup_hashes[i] == item_hash) return 1;
    }
    if (g.game_base) {
        __try {
            get_item_meta_fn fn_meta = (get_item_meta_fn)(uintptr_t)(g.game_base + RVA_GET_ITEM_META);
            const uint8_t *meta = (const uint8_t *)fn_meta(0, item_hash);
            if (meta && *(const uint32_t *)(meta + 0x18) == MAKEUP_CATEGORY_HASH)
                return 1;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return 0;
}

static item_set_node_t *find_node_by_hash(item_set_node_t *node, uint32_t target_hash, int depth)
{
    if (!node || depth > 8) return NULL;
    if (node->hash == target_hash) return node;
    if (node->children && node->child_count > 0 && node->child_count <= 256) {
        for (uint16_t i = 0; i < node->child_count; ++i) {
            item_set_node_t *found = find_node_by_hash(node->children[i], target_hash, depth + 1);
            if (found) return found;
        }
    }
    return NULL;
}

static item_set_node_t *find_mag_node(item_set_node_t *node, int depth)
{
    if (!node || depth > 8) return NULL;
    if (node->entries && node->entry_count > 0 && node->entry_count <= MAX_MAG_ITEMS) {
        int has_mag = 0, has_salon = 0;
        for (uint16_t i = 0; i < node->entry_count; ++i) {
            uint32_t h = 0;
            memcpy(&h, node->entries + (size_t)i * ENTRY_STRIDE, 4);
            if (h == KNOWN_MAGAZINE_MAKEUP_ITEM) has_mag = 1;
            if (h == KNOWN_SALON_MAKEUP_ITEM)    has_salon = 1;
        }
        if (has_mag && !has_salon) return node;
    }
    if (node->children && node->child_count > 0 && node->child_count <= 256) {
        for (uint16_t i = 0; i < node->child_count; ++i) {
            item_set_node_t *found = find_mag_node(node->children[i], depth + 1);
            if (found) return found;
        }
    }
    return NULL;
}

static uint8_t *find_cost_record(uint8_t *arr, uint16_t count, uint32_t item_hash)
{
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t h = *(const uint32_t *)(arr + (size_t)mid * COST_REC_STRIDE);
        if (h < item_hash) lo = mid + 1;
        else hi = mid;
    }
    if (lo < count) {
        uint8_t *rec = arr + (size_t)lo * COST_REC_STRIDE;
        if (*(const uint32_t *)rec == item_hash) return rec;
    }
    return NULL;
}

static int is_in_entry_list(const uint8_t *entries, uint16_t count, uint32_t target_hash)
{
    if (!entries || count == 0) return 0;
    for (uint16_t i = 0; i < count; ++i) {
        uint32_t h = 0;
        memcpy(&h, entries + (size_t)i * ENTRY_STRIDE, 4);
        if (h == target_hash) return 1;
    }
    return 0;
}

/* Recursively collect unlockable Salon hairstyles AND register each Salon hair submenu */
static void collect_hair_category_recursive(hair_category_t *hc, item_set_node_t *node, int depth)
{
    if (!hc || !node || depth > 6) return;
    if (node->hash == SET_HAIR_NONE_NODE) return;

    if (node->entries && node->entry_count > 0 && node->entry_count <= 256) {
        /* Register this Salon/Barber node as a dynamic submenu candidate for Home Mirror */
        if (hc->submenu_count < MAX_HAIR_SUBMENUS) {
            hair_submenu_t *sub = &hc->submenus[hc->submenu_count++];
            memset(sub, 0, sizeof(*sub));
            sub->src_node = node;
            memcpy(&sub->node, node, sizeof(item_set_node_t));
            sub->node.children    = NULL;
            sub->node.child_count = 0;
            sub->node.child_cap   = 0;
            sub->node.entries     = sub->entries_buf;
            sub->node.entry_count = 0;
            sub->node.entry_cap   = MAX_HAIR_SUB_ENTRIES;
        }

        for (uint16_t i = 0; i < node->entry_count && hc->item_count < MAX_SALON_HAIR_ITEMS; ++i) {
            const uint8_t *ent = node->entries + (size_t)i * ENTRY_STRIDE;
            uint32_t h = 0;
            memcpy(&h, ent, 4);
            if (h == 0) continue;
            if (is_in_entry_list(hc->orig_entries, hc->orig_entry_count, h)) continue;

            int dup = 0;
            for (uint32_t j = 0; j < hc->item_count; ++j) {
                if (hc->items[j].hash == h) { dup = 1; break; }
            }
            if (dup) continue;

            unlockable_item_t *hi = &hc->items[hc->item_count++];
            memset(hi, 0, sizeof(*hi));
            hi->hash = h;
            memcpy(hi->catalog_entry, ent, ENTRY_STRIDE);
            hi->cost_slot = MAX_COST_SLOTS;
            hi->curr_slot = MAX_CURR_SLOTS;
            if (g.cfg_hair_mode == SALON_MODE_ALL) {
                hi->owned = 1;
            } else if (g.cfg_hair_mode == SALON_MODE_EARNED) {
                hi->owned = is_preloaded_unlock(h);
            }
        }
    }

    if (node->children && node->child_count > 0 && node->child_count <= 64) {
        for (uint16_t i = 0; i < node->child_count; ++i) {
            collect_hair_category_recursive(hc, node->children[i], depth + 1);
        }
    }
}

static int is_hair_category_owned(const hair_category_t *hc, uint32_t h)
{
    for (uint32_t i = 0; i < hc->item_count; ++i) {
        if (hc->items[i].hash == h) return hc->items[i].owned;
    }
    return 0;
}

/* Rebuild the Home Mirror Makeup "Styles" list: 3 Home defaults + owned Salon makeup */
static void rebuild_home_makeup_list(void)
{
    if (!g.home_makeup_node || !g.orig_home_entries) return;
    uint16_t out_cnt = g.orig_home_entry_count;
    if (out_cnt > MAX_HOME_STYLE_ENTRIES) out_cnt = MAX_HOME_STYLE_ENTRIES;
    memcpy(g.home_styles_buf, g.orig_home_entries, (size_t)out_cnt * ENTRY_STRIDE);

    if (g.cfg_makeup_mode != SALON_MODE_OFF) {
        for (uint32_t i = 0; i < g.salon_makeup_count && out_cnt < MAX_HOME_STYLE_ENTRIES; ++i) {
            if (!g.salon_makeup[i].owned) continue;
            if (is_in_entry_list(g.home_styles_buf, out_cnt, g.salon_makeup[i].hash)) continue;
            memcpy(g.home_styles_buf + (size_t)out_cnt * ENTRY_STRIDE,
                   g.salon_makeup[i].catalog_entry, ENTRY_STRIDE);
            ++out_cnt;
        }
    }

    g.home_default_node.entries     = g.home_styles_buf;
    g.home_default_node.entry_count = out_cnt;
    g.home_default_node.entry_cap   = MAX_HOME_STYLE_ENTRIES;
}

/* Rebuild a Home Mirror hair/facial-hair node into dynamic native submenus (only showing submenus with >= 1 owned/default style) */
static void rebuild_hair_category_list(hair_category_t *hc)
{
    if (!hc || !hc->home_node || !hc->orig_entries) return;

    if (g.cfg_hair_mode == SALON_MODE_OFF || hc->submenu_count == 0) {
        hc->home_node->children    = hc->orig_children;
        hc->home_node->child_count = hc->orig_child_count;
        hc->home_node->child_cap   = hc->orig_child_cap;
        hc->home_node->entries     = hc->orig_entries;
        hc->home_node->entry_count = hc->orig_entry_count;
        hc->home_node->entry_cap   = hc->orig_entry_cap;
        return;
    }

    uint16_t active_children = 0;
    for (uint32_t s = 0; s < hc->submenu_count; ++s) {
        hair_submenu_t *sub = &hc->submenus[s];
        uint16_t out_cnt = 0;
        if (sub->src_node && sub->src_node->entries) {
            for (uint16_t i = 0; i < sub->src_node->entry_count && out_cnt < MAX_HAIR_SUB_ENTRIES; ++i) {
                const uint8_t *ent = sub->src_node->entries + (size_t)i * ENTRY_STRIDE;
                uint32_t h = 0;
                memcpy(&h, ent, 4);
                if (h == 0) continue;
                int is_def = is_in_entry_list(hc->orig_entries, hc->orig_entry_count, h);
                if (!is_def && !is_hair_category_owned(hc, h)) continue;
                if (is_in_entry_list(sub->entries_buf, out_cnt, h)) continue;
                memcpy(sub->entries_buf + (size_t)out_cnt * ENTRY_STRIDE, ent, ENTRY_STRIDE);
                ++out_cnt;
            }
        }
        sub->node.entries     = sub->entries_buf;
        sub->node.entry_count = out_cnt;
        sub->node.entry_cap   = MAX_HAIR_SUB_ENTRIES;
        if (out_cnt > 0 && active_children < MAX_HAIR_SUBMENUS) {
            hc->new_children[active_children++] = &sub->node;
        }
    }

    /* Guarantee every vanilla home default style is present in at least submenu 0 */
    if (hc->submenu_count > 0) {
        hair_submenu_t *sub0 = &hc->submenus[0];
        for (uint16_t d = 0; d < hc->orig_entry_count; ++d) {
            const uint8_t *dent = hc->orig_entries + (size_t)d * ENTRY_STRIDE;
            uint32_t dh = 0;
            memcpy(&dh, dent, 4);
            if (dh == 0) continue;
            int found = 0;
            for (uint32_t s = 0; s < hc->submenu_count && !found; ++s) {
                if (is_in_entry_list(hc->submenus[s].entries_buf, hc->submenus[s].node.entry_count, dh))
                    found = 1;
            }
            if (!found && sub0->node.entry_count < MAX_HAIR_SUB_ENTRIES) {
                memcpy(sub0->entries_buf + (size_t)sub0->node.entry_count * ENTRY_STRIDE, dent, ENTRY_STRIDE);
                sub0->node.entry_count++;
                int in_children = 0;
                for (uint16_t c = 0; c < active_children; ++c) {
                    if (hc->new_children[c] == &sub0->node) { in_children = 1; break; }
                }
                if (!in_children && active_children < MAX_HAIR_SUBMENUS) {
                    hc->new_children[active_children++] = &sub0->node;
                }
            }
        }
    }

    if (active_children >= 2) {
        hc->home_node->entries     = NULL;
        hc->home_node->entry_count = 0;
        hc->home_node->entry_cap   = 0;
        hc->home_node->children    = hc->new_children;
        hc->home_node->child_count = active_children;
        hc->home_node->child_cap   = active_children;
    } else if (active_children == 1) {
        /* Single active category: keep flat so there's no redundant 1-item submenu */
        item_set_node_t *only = hc->new_children[0];
        hc->home_node->children    = NULL;
        hc->home_node->child_count = 0;
        hc->home_node->child_cap   = 0;
        hc->home_node->entries     = only->entries;
        hc->home_node->entry_count = only->entry_count;
        hc->home_node->entry_cap   = only->entry_cap;
    }
}

/* Apply current ownership & pricing state for a single unlockable item in AcquireCostMgr */
static void update_unlockable_cost_seh(unlockable_item_t *it, salon_mode_t mode,
                                       uint32_t unlock_pct, uint32_t reapply_pct)
{
    if (!it || !it->cost_rec || it->cost_slot >= MAX_COST_SLOTS) return;

    __try {
        uint8_t *pool = g.cost_pools[it->cost_slot];
        uint16_t out_cnt = 0;

        if (it->owned && g.has_home_cost_def) {
            memcpy(pool, g.home_cost_def, COST_DEF_STRIDE);
            out_cnt = 1;
        }

        uint32_t target_price = it->base_price;
        if (mode == SALON_MODE_EARNED && it->has_salon_cost) {
            target_price = it->owned
                ? scale_price(it->base_price, reapply_pct)
                : scale_price(it->base_price, unlock_pct);
        }

        for (uint16_t k = 0; k < it->orig_count && out_cnt < MAX_COSTS_PER_ITEM; ++k) {
            const uint8_t *src = it->orig_costs + (size_t)k * COST_DEF_STRIDE;
            uint32_t ctype = *(const uint32_t *)src;
            if (ctype == COST_TYPE_HOME_FREE && it->owned) continue;

            uint8_t *dst = pool + (size_t)out_cnt * COST_DEF_STRIDE;
            memcpy(dst, src, COST_DEF_STRIDE);

            if (ctype == COST_TYPE_SALON && it->has_salon_cost &&
                mode == SALON_MODE_EARNED && it->curr_slot < MAX_CURR_SLOTS) {
                g.curr_pools[it->curr_slot][0] = it->curr_hash;
                g.curr_pools[it->curr_slot][1] = target_price;
                *(uint32_t **)(dst + 0x10) = g.curr_pools[it->curr_slot];
                *(uint16_t *)(dst + 0x18)  = 1;
                *(uint16_t *)(dst + 0x1A)  = 1;
            }
            ++out_cnt;
        }

        *(uint8_t **)(it->cost_rec + 0x18) = pool;
        *(uint16_t *)(it->cost_rec + 0x20) = out_cnt;
        *(uint16_t *)(it->cost_rec + 0x22) = out_cnt;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void init_unlockable_costs(uint8_t *arr, uint16_t count,
                                  unlockable_item_t *items, uint32_t item_cnt,
                                  salon_mode_t mode, uint32_t unlock_pct, uint32_t reapply_pct,
                                  const char *label)
{
    if (mode == SALON_MODE_OFF || item_cnt == 0) return;

    uint32_t patched = 0, owned = 0;
    for (uint32_t i = 0; i < item_cnt && g.patched_cost_count < MAX_COST_SLOTS; ++i) {
        unlockable_item_t *it = &items[i];
        uint8_t *rec = find_cost_record(arr, count, it->hash);
        if (!rec) continue;

        uint8_t *orig_costs = *(uint8_t **)(rec + 0x18);
        uint16_t orig_cnt   = *(const uint16_t *)(rec + 0x20);
        uint16_t orig_cap   = *(const uint16_t *)(rec + 0x22);
        if (!orig_costs || orig_cnt == 0 || orig_cnt >= MAX_COSTS_PER_ITEM) continue;

        it->cost_rec       = rec;
        it->orig_costs     = orig_costs;
        it->orig_count     = orig_cnt;
        it->orig_cap       = orig_cap;
        it->has_salon_cost = 0;
        it->base_price     = 0;
        it->curr_hash      = CURRENCY_CASH;

        for (uint16_t k = 0; k < orig_cnt; ++k) {
            const uint8_t *cd = orig_costs + (size_t)k * COST_DEF_STRIDE;
            if (*(const uint32_t *)cd == COST_TYPE_SALON) {
                const uint32_t *curr = *(const uint32_t *const *)(cd + 0x10);
                uint16_t ccnt = *(const uint16_t *)(cd + 0x18);
                if (curr && ccnt >= 1) {
                    it->curr_hash      = curr[0];
                    it->base_price     = curr[1];
                    it->has_salon_cost = 1;
                }
                break;
            }
        }

        uint32_t slot = g.patched_cost_count++;
        it->cost_slot = slot;
        if (it->has_salon_cost && g.curr_pool_count < MAX_CURR_SLOTS) {
            it->curr_slot = g.curr_pool_count++;
        }
        g.cost_backups[slot].rec        = rec;
        g.cost_backups[slot].orig_costs = orig_costs;
        g.cost_backups[slot].orig_count = orig_cnt;
        g.cost_backups[slot].orig_cap   = orig_cap;

        update_unlockable_cost_seh(it, mode, unlock_pct, reapply_pct);
        ++patched;
        if (it->owned) ++owned;
    }

    char msg[224];
    snprintf(msg, sizeof(msg),
             "%s mode=%s: %u/%u patched (%u owned at home; unlock=%u%%, reapply=%u%%)",
             label, mode_name(mode), patched, item_cnt, owned, unlock_pct, reapply_pct);
    log_line(msg);
}

static void patch_acquire_costs_seh(void)
{
    __try {
        if (!g.game_base) return;

        uint8_t *mgr = *(uint8_t **)(uintptr_t)(g.game_base + RVA_ACQUIRE_COST_MGR_PTR);
        if (!mgr) return;

        uint8_t *arr   = *(uint8_t **)(mgr + 0x30);
        uint16_t count = *(const uint16_t *)(mgr + 0x38);
        if (!arr || count == 0) return;

        uint8_t *tmpl_rec = find_cost_record(arr, count, KNOWN_HOME_MAKEUP_ITEM);
        if (!tmpl_rec) return;

        uint8_t *tmpl_costs = *(uint8_t **)(tmpl_rec + 0x18);
        uint16_t tmpl_cnt   = *(const uint16_t *)(tmpl_rec + 0x20);
        g.has_home_cost_def = 0;

        for (uint16_t k = 0; k < tmpl_cnt; ++k) {
            const uint8_t *cd = tmpl_costs + (size_t)k * COST_DEF_STRIDE;
            if (*(const uint32_t *)cd == COST_TYPE_HOME_FREE) {
                memcpy(g.home_cost_def, cd, COST_DEF_STRIDE);
                g.has_home_cost_def = 1;
                break;
            }
        }
        if (!g.has_home_cost_def) return;

        /* 1. Magazine makeup items: prepend Home Free (0x3B79583B), keep vanilla Salon price */
        uint32_t mag_patched = 0;
        for (uint32_t i = 0; i < g.mag_count && g.patched_cost_count < MAX_COST_SLOTS; ++i) {
            uint32_t item_hash = g.mag_hashes[i];
            if (item_hash == 0) continue;

            uint8_t *rec = find_cost_record(arr, count, item_hash);
            if (!rec) continue;

            uint8_t *orig_costs = *(uint8_t **)(rec + 0x18);
            uint16_t orig_cnt   = *(const uint16_t *)(rec + 0x20);
            uint16_t orig_cap   = *(const uint16_t *)(rec + 0x22);

            int already_has_home = 0;
            for (uint16_t k = 0; k < orig_cnt; ++k) {
                if (*(const uint32_t *)(orig_costs + (size_t)k * COST_DEF_STRIDE) == COST_TYPE_HOME_FREE) {
                    already_has_home = 1;
                    break;
                }
            }
            if (already_has_home || orig_cnt >= MAX_COSTS_PER_ITEM) continue;

            uint32_t slot = g.patched_cost_count++;
            uint8_t *pool = g.cost_pools[slot];
            memcpy(pool, g.home_cost_def, COST_DEF_STRIDE);
            if (orig_costs && orig_cnt > 0) {
                memcpy(pool + COST_DEF_STRIDE, orig_costs, (size_t)orig_cnt * COST_DEF_STRIDE);
            }

            g.cost_backups[slot].rec        = rec;
            g.cost_backups[slot].orig_costs = orig_costs;
            g.cost_backups[slot].orig_count = orig_cnt;
            g.cost_backups[slot].orig_cap   = orig_cap;

            uint16_t new_cnt = (uint16_t)(orig_cnt + 1);
            *(uint8_t **)(rec + 0x18) = pool;
            *(uint16_t *)(rec + 0x20) = new_cnt;
            *(uint16_t *)(rec + 0x22) = new_cnt;
            ++mag_patched;
        }

        char msg[192];
        snprintf(msg, sizeof(msg),
                 "Patched Home Free acquire cost (0x3B79583B) onto %u/%u magazine makeup items",
                 mag_patched, g.mag_count);
        log_line(msg);

        /* 2. Salon Makeup items */
        init_unlockable_costs(arr, count, g.salon_makeup, g.salon_makeup_count,
                              g.cfg_makeup_mode, g.cfg_makeup_unlock_pct, g.cfg_makeup_reapply_pct,
                              "Salon makeup");

        /* 3. Salon / Barber Hair & Facial Hair items */
        if (g.lucia_hair.item_count > 0) {
            init_unlockable_costs(arr, count, g.lucia_hair.items, g.lucia_hair.item_count,
                                  g.cfg_hair_mode, g.cfg_hair_unlock_pct, g.cfg_hair_reapply_pct,
                                  g.lucia_hair.cost_label);
        }
        if (g.jason_hair.item_count > 0) {
            init_unlockable_costs(arr, count, g.jason_hair.items, g.jason_hair.item_count,
                                  g.cfg_hair_mode, g.cfg_hair_unlock_pct, g.cfg_hair_reapply_pct,
                                  g.jason_hair.cost_label);
        }
        if (g.jason_facial.item_count > 0) {
            init_unlockable_costs(arr, count, g.jason_facial.items, g.jason_facial.item_count,
                                  g.cfg_hair_mode, g.cfg_hair_unlock_pct, g.cfg_hair_reapply_pct,
                                  g.jason_facial.cost_label);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_line("patch_acquire_costs: SEH exception caught safely");
    }
}

static void unlock_salon_makeup_if_needed(uint32_t item_hash)
{
    if (g.cfg_makeup_mode != SALON_MODE_EARNED || item_hash == 0) return;

    EnterCriticalSection(&g.cs);
    for (uint32_t i = 0; i < g.salon_makeup_count; ++i) {
        unlockable_item_t *it = &g.salon_makeup[i];
        if (it->hash == item_hash) {
            if (!it->owned) {
                it->owned = 1;
                update_unlockable_cost_seh(it, g.cfg_makeup_mode,
                                           g.cfg_makeup_unlock_pct, g.cfg_makeup_reapply_pct);
                rebuild_home_makeup_list();
                save_unlocked_file();

                uint32_t old_p = scale_price(it->base_price, g.cfg_makeup_unlock_pct);
                uint32_t new_p = scale_price(it->base_price, g.cfg_makeup_reapply_pct);
                char buf[192];
                snprintf(buf, sizeof(buf),
                         "Unlocked Salon makeup 0x%08X for Home Mirror (Salon price $%u -> $%u)",
                         item_hash, old_p, new_p);
                log_line(buf);
            }
            break;
        }
    }
    LeaveCriticalSection(&g.cs);
}

static void unlock_hair_category_if_needed(hair_category_t *hc, uint32_t item_hash)
{
    if (!hc || g.cfg_hair_mode != SALON_MODE_EARNED || item_hash == 0) return;

    EnterCriticalSection(&g.cs);
    for (uint32_t i = 0; i < hc->item_count; ++i) {
        unlockable_item_t *it = &hc->items[i];
        if (it->hash == item_hash) {
            if (!it->owned) {
                it->owned = 1;
                update_unlockable_cost_seh(it, g.cfg_hair_mode,
                                           g.cfg_hair_unlock_pct, g.cfg_hair_reapply_pct);
                rebuild_hair_category_list(hc);
                save_unlocked_file();

                uint32_t old_p = scale_price(it->base_price, g.cfg_hair_unlock_pct);
                uint32_t new_p = scale_price(it->base_price, g.cfg_hair_reapply_pct);
                char buf[192];
                snprintf(buf, sizeof(buf),
                         "Unlocked %s 0x%08X for Home Mirror (Salon/Barber price $%u -> $%u)",
                         hc->unlock_label ? hc->unlock_label : "hair", item_hash, old_p, new_p);
                log_line(buf);
            }
            break;
        }
    }
    LeaveCriticalSection(&g.cs);
}

static void setup_hair_category(hair_category_t *hc, item_set_node_t *home_node, item_set_node_t *salon_node,
                                const char *cost_label, const char *unlock_label, const char *log_name)
{
    memset(hc, 0, sizeof(*hc));
    hc->cost_label   = cost_label;
    hc->unlock_label = unlock_label;
    if (!home_node || !salon_node || !home_node->entries || home_node->entry_count == 0 ||
        g.cfg_hair_mode == SALON_MODE_OFF) {
        return;
    }

    hc->home_node        = home_node;
    hc->orig_children    = home_node->children;
    hc->orig_child_count = home_node->child_count;
    hc->orig_child_cap   = home_node->child_cap;
    hc->orig_entries     = home_node->entries;
    hc->orig_entry_count = home_node->entry_count;
    hc->orig_entry_cap   = home_node->entry_cap;

    collect_hair_category_recursive(hc, salon_node, 0);
    rebuild_hair_category_list(hc);

    char msg[224];
    snprintf(msg, sizeof(msg),
             "%s: %u active submenus (%u total categories, %u styles tracked)",
             log_name,
             (unsigned)(home_node->child_count ? home_node->child_count : 1),
             (unsigned)hc->submenu_count, (unsigned)hc->item_count);
    log_line(msg);
}

static int try_patch_catalog_and_costs_seh(void)
{
    int ok = 0;
    __try {
        if (!g.game_base) return 0;
        const uint8_t *mgr = *(const uint8_t *const *)(uintptr_t)(g.game_base + RVA_CATALOG_MGR_PTR);
        if (!mgr) return 0;

        const uint8_t *catalogs = *(const uint8_t *const *)(mgr + 0x10);
        uint16_t cat_count      = *(const uint16_t *)(mgr + 0x18);
        if (!catalogs || cat_count == 0 || cat_count > 4096) return 0;

        item_set_node_t *home_makeup       = NULL;
        item_set_node_t *home_hair         = NULL;
        item_set_node_t *salon_mag         = NULL;
        item_set_node_t *salon_styles      = NULL;
        item_set_node_t *salon_hair        = NULL;
        item_set_node_t *jason_home_hair   = NULL;
        item_set_node_t *jason_home_facial = NULL;
        item_set_node_t *barber_hair       = NULL;
        item_set_node_t *barber_facial     = NULL;

        for (uint16_t c = 0; c < cat_count; ++c) {
            const uint8_t *cat = catalogs + (size_t)c * CATALOG_ENTRY_STRIDE;
            uint32_t cat_hash  = *(const uint32_t *)(cat + 0x00);
            item_set_node_t *const *roots = *(item_set_node_t *const *const *)(cat + 0x08);
            uint16_t root_count = *(const uint16_t *)(cat + 0x10);
            if (!roots || root_count == 0 || root_count > 512) continue;

            if (cat_hash == CATALOG_HOME_MIRROR) {
                for (uint16_t r = 0; r < root_count; ++r) {
                    if (!home_makeup) home_makeup = find_node_by_hash(roots[r], SET_HOME_MAKEUP, 0);
                    if (!home_hair)   home_hair   = find_node_by_hash(roots[r], SET_HAIR_STYLES, 0);
                }
            } else if (cat_hash == CATALOG_SALON) {
                for (uint16_t r = 0; r < root_count; ++r) {
                    if (!salon_mag)    salon_mag    = find_mag_node(roots[r], 0);
                    if (!salon_styles) salon_styles = find_node_by_hash(roots[r], SET_SALON_MAKEUP_STYLES, 0);
                    if (!salon_hair)   salon_hair   = find_node_by_hash(roots[r], SET_HAIR_STYLES, 0);
                }
            } else if (cat_hash == CATALOG_JASON_MIRROR) {
                for (uint16_t r = 0; r < root_count; ++r) {
                    if (!jason_home_hair)   jason_home_hair   = find_node_by_hash(roots[r], SET_HAIR_STYLES, 0);
                    if (!jason_home_facial) jason_home_facial = find_node_by_hash(roots[r], SET_FACIAL_HAIR, 0);
                }
            } else if (cat_hash == CATALOG_BARBER) {
                for (uint16_t r = 0; r < root_count; ++r) {
                    if (!barber_hair)   barber_hair   = find_node_by_hash(roots[r], SET_HAIR_STYLES, 0);
                    if (!barber_facial) barber_facial = find_node_by_hash(roots[r], SET_FACIAL_HAIR, 0);
                }
            }
        }

        if (!home_makeup || !salon_mag || !salon_styles) return 0;

        register_makeup_entries(home_makeup->entries,  home_makeup->entry_count);
        register_makeup_entries(salon_styles->entries, salon_styles->entry_count);
        register_makeup_entries(salon_mag->entries,    salon_mag->entry_count);

        g.mag_node  = salon_mag;
        g.mag_count = salon_mag->entry_count;
        if (g.mag_count > MAX_MAG_ITEMS) g.mag_count = MAX_MAG_ITEMS;
        for (uint32_t i = 0; i < g.mag_count; ++i) {
            memcpy(&g.mag_hashes[i], salon_mag->entries + (size_t)i * ENTRY_STRIDE, 4);
        }

        /* Collect all Salon makeup styles */
        g.salon_makeup_count = 0;
        if (salon_styles->entries && salon_styles->entry_count > 0) {
            uint16_t sc = salon_styles->entry_count;
            if (sc > MAX_SALON_MAKEUP_ITEMS) sc = MAX_SALON_MAKEUP_ITEMS;
            for (uint16_t i = 0; i < sc; ++i) {
                const uint8_t *ent = salon_styles->entries + (size_t)i * ENTRY_STRIDE;
                uint32_t h = 0;
                memcpy(&h, ent, 4);
                if (h == 0) continue;
                unlockable_item_t *si = &g.salon_makeup[g.salon_makeup_count++];
                memset(si, 0, sizeof(*si));
                si->hash = h;
                memcpy(si->catalog_entry, ent, ENTRY_STRIDE);
                si->cost_slot = MAX_COST_SLOTS;
                si->curr_slot = MAX_CURR_SLOTS;
                if (g.cfg_makeup_mode == SALON_MODE_ALL) {
                    si->owned = 1;
                } else if (g.cfg_makeup_mode == SALON_MODE_EARNED) {
                    si->owned = is_preloaded_unlock(h);
                }
            }
        }

        /* Patch Home Mirror Makeup */
        if (home_makeup->entry_count > 0 && home_makeup->child_count == 0) {
            g.home_makeup_node      = home_makeup;
            g.orig_home_children    = home_makeup->children;
            g.orig_home_child_count = home_makeup->child_count;
            g.orig_home_child_cap   = home_makeup->child_cap;
            g.orig_home_entries     = home_makeup->entries;
            g.orig_home_entry_count = home_makeup->entry_count;
            g.orig_home_entry_cap   = home_makeup->entry_cap;

            memcpy(&g.home_default_node, salon_styles, sizeof(item_set_node_t));
            g.home_default_node.children    = NULL;
            g.home_default_node.child_count = 0;
            g.home_default_node.child_cap   = 0;
            rebuild_home_makeup_list();

            g.new_home_children[0] = &g.home_default_node;
            g.new_home_children[1] = salon_mag;

            home_makeup->entries     = NULL;
            home_makeup->entry_count = 0;
            home_makeup->entry_cap   = 0;
            home_makeup->children    = g.new_home_children;
            home_makeup->child_count = 2;
            home_makeup->child_cap   = 2;

            char msg[224];
            snprintf(msg, sizeof(msg),
                     "Home Makeup: 2 submenus (%u styles + %u magazine; %u total makeup hashes tracked)",
                     (unsigned)g.home_default_node.entry_count, (unsigned)g.mag_count, (unsigned)g.all_makeup_count);
            log_line(msg);
        }

        /* Collect & patch Home Mirror Hair & Facial Hair (Lucia & Jason; coloring stays Salon/Barber-exclusive) */
        setup_hair_category(&g.lucia_hair,   home_hair,         salon_hair,    "Salon hair  ", "Salon hair",         "Lucia Home Hair");
        setup_hair_category(&g.jason_hair,   jason_home_hair,   barber_hair,   "Barber hair ", "Barber hair",        "Jason Home Hair");
        setup_hair_category(&g.jason_facial, jason_home_facial, barber_facial, "Barber beard", "Barber facial hair", "Jason Facial Hair");

        patch_acquire_costs_seh();
        ok = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_line("try_patch_catalog_and_costs: SEH exception caught safely");
    }
    return ok;
}

static void ensure_patched(void)
{
    if (InterlockedCompareExchange(&g.patched, 0, 0) != 0) return;
    EnterCriticalSection(&g.cs);
    if (!g.patched) {
        if (try_patch_catalog_and_costs_seh()) {
            InterlockedExchange(&g.patched, 1);
        }
    }
    LeaveCriticalSection(&g.cs);
}

/* Preserve any makeup items in an outfit collection across REM_OUTFIT_TAG / REM_OUTFIT_TAG_VAL
 * and reset their degradation state to Stage 0 (0x44E21C90 = freshly applied). */
static void wrap_rem_outfit_tag(rage_native_ctx_t *ctx, native_handler_fn orig, const char *label)
{
    uint32_t coll_handle = (ctx && ctx->args && ctx->arg_count >= 1) ? (uint32_t)ctx->args[0] : 0;
    uint32_t tag_hash    = (ctx && ctx->args && ctx->arg_count >= 2) ? (uint32_t)ctx->args[1] : 0;

    if (GetTickCount64() <= g.mirror_menu_until || !g.game_base || (coll_handle & 0xFFFFu) == 0xFFFFu) {
        if (orig) orig(ctx);
        return;
    }

    uint32_t saved_items[8];
    uint32_t saved_cnt = 0;

    __try {
        get_coll_obj_fn fn_coll = (get_coll_obj_fn)(uintptr_t)(g.game_base + RVA_GET_COLL_OBJ);
        uint8_t *coll = (uint8_t *)fn_coll(coll_handle);
        if (coll) {
            uint32_t cnt = *(const uint32_t *)(coll + 0x4C);
            const uint32_t *pairs = *(const uint32_t *const *)(coll + 0x50);
            if (pairs && cnt > 0 && cnt <= 256) {
                for (uint32_t i = 0; i < cnt && saved_cnt < 8; ++i) {
                    uint32_t h = pairs[i * 2];
                    if (is_any_makeup_item(h)) {
                        saved_items[saved_cnt++] = h;
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    if (orig) orig(ctx);

    if (saved_cnt > 0) {
        __try {
            get_coll_obj_fn fn_coll = (get_coll_obj_fn)(uintptr_t)(g.game_base + RVA_GET_COLL_OBJ);
            uint8_t *coll = (uint8_t *)fn_coll(coll_handle);
            if (coll) {
                uint32_t cnt = *(const uint32_t *)(coll + 0x4C);
                uint32_t *pairs = *(uint32_t **)(coll + 0x50);
                if (pairs && cnt <= 256) {
                    for (uint32_t s = 0; s < saved_cnt; ++s) {
                        uint32_t h = saved_items[s];
                        int still_present = 0;
                        for (uint32_t i = 0; i < cnt; ++i) {
                            if (pairs[i * 2] == h) {
                                pairs[i * 2 + 1] = MAKEUP_STATE_FRESH;
                                still_present = 1;
                                break;
                            }
                        }
                        if (!still_present) {
                            pairs[cnt * 2]     = h;
                            pairs[cnt * 2 + 1] = MAKEUP_STATE_FRESH;
                            ++cnt;
                            *(uint32_t *)(coll + 0x4C) = cnt;
                            char buf[192];
                            snprintf(buf, sizeof(buf),
                                     "Sink %s: restored makeup 0x%08X (Fresh) in coll=0x%08X (tag=0x%08X)",
                                     label, h, coll_handle, tag_hash);
                            EnterCriticalSection(&g.cs);
                            log_line(buf);
                            LeaveCriticalSection(&g.cs);
                        }
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

static void detour_rem_outfit_tag(rage_native_ctx_t *ctx)
{
    wrap_rem_outfit_tag(ctx, g.orig_rem_outfit_tag, "REM_OUTFIT_TAG");
}

static void detour_rem_outfit_tag_val(rage_native_ctx_t *ctx)
{
    wrap_rem_outfit_tag(ctx, g.orig_rem_outfit_tag_val, "REM_OUTFIT_TAG_VAL");
}

static uint8_t detour_remove_groom(uint32_t item_hash, uint32_t slot_guid)
{
    if (GetTickCount64() > g.mirror_menu_until && is_any_makeup_item(item_hash)) {
        if (g.game_base) {
            __try {
                set_groom_state_fn fn_set = (set_groom_state_fn)(uintptr_t)(g.game_base + RVA_SET_GROOM_ITEM_STATE);
                uint32_t fresh_pair[2] = { item_hash, MAKEUP_STATE_FRESH };
                fn_set(fresh_pair, slot_guid);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "Sink REMOVE_GROOM: preserved & refreshed makeup 0x%08X in coll=0x%08X",
                 item_hash, slot_guid);
        EnterCriticalSection(&g.cs);
        log_line(buf);
        LeaveCriticalSection(&g.cs);
        return 1;
    }
    return g.orig_remove_groom ? g.orig_remove_groom(item_hash, slot_guid) : 0;
}

static void reset_perschar_makeup_timer_seh(void)
{
    __try {
        if (!g.game_base) return;
        get_perschar_time_fn fn_time = (get_perschar_time_fn)(uintptr_t)(g.game_base + RVA_GET_PERSCHAR_TIME);
        uint16_t cnt = *(const uint16_t *)(uintptr_t)(g.game_base + RVA_PERSCHAR_TABLE_CNT);
        uint8_t *tbl = *(uint8_t **)(uintptr_t)(g.game_base + RVA_PERSCHAR_TABLE_PTR);
        if (!tbl || cnt == 0) return;
        uint32_t lo = 0, hi = cnt;
        while (lo < hi) {
            uint32_t mid = lo + ((hi - lo) >> 1);
            uint32_t h = *(const uint32_t *)(tbl + (size_t)mid * PERSCHAR_REC_STRIDE);
            if (h < PERSCHAR_LUCIA) lo = mid + 1;
            else hi = mid;
        }
        if (lo < cnt) {
            uint8_t *rec = tbl + (size_t)lo * PERSCHAR_REC_STRIDE;
            if (*(const uint32_t *)rec == PERSCHAR_LUCIA) {
                *(uint32_t *)(rec + 0x34) = MAKEUP_STATE_FRESH;
                *(uint64_t *)(rec + 0x38) = (uint64_t)fn_time(PERSCHAR_LUCIA);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void detour_remove_single(void *inv_obj, uint32_t *out_tx_id, const void *req_desc, uint8_t flag)
{
    uint32_t inv_id = 0;
    uint32_t item_hash = 0;

    if (inv_obj && req_desc) {
        __try {
            void **vt = *(void ***)inv_obj;
            inv_id = ((inv_get_id_fn)vt[1])(inv_obj);
            item_hash = *(const uint32_t *)((const uint8_t *)req_desc + 0x30);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    if (inv_id == INV_ID_LUCIA && GetTickCount64() > g.mirror_menu_until && is_any_makeup_item(item_hash)) {
        if (out_tx_id && g.game_base) {
            __try { *out_tx_id = *(const uint32_t *)(uintptr_t)(g.game_base + RVA_INVALID_TX_ID); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        g.block_fallback_until = GetTickCount64() + 1000ull;
        reset_perschar_makeup_timer_seh();

        char buf[160];
        snprintf(buf, sizeof(buf),
                 "Sink Freshen Up: preserved & refreshed makeup 0x%08X",
                 item_hash);
        EnterCriticalSection(&g.cs);
        log_line(buf);
        LeaveCriticalSection(&g.cs);
        return;
    }

    if (g.orig_remove_single) g.orig_remove_single(inv_obj, out_tx_id, req_desc, flag);
}

static uint8_t detour_exec_tx(void *inv_obj, void *tx_req)
{
    uint64_t ret_rva = (uint64_t)(uintptr_t)_ReturnAddress() - g.game_base;
    uint32_t inv_id = 0;
    if (inv_obj) {
        __try {
            void **vt = *(void ***)inv_obj;
            inv_id = ((inv_get_id_fn)vt[1])(inv_obj);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    if (inv_id == INV_ID_LUCIA && ret_rva == 0x00DAABCAull &&
        GetTickCount64() <= g.block_fallback_until) {
        EnterCriticalSection(&g.cs);
        log_line("Sink Freshen Up: blocked fallback removal tx (0x00DAABCA)");
        LeaveCriticalSection(&g.cs);
        return 0;
    }

    return g.orig_exec_tx ? g.orig_exec_tx(inv_obj, tx_req) : 0;
}

static void restore_hair_category(hair_category_t *hc)
{
    if (hc && hc->home_node) {
        hc->home_node->children    = hc->orig_children;
        hc->home_node->child_count = hc->orig_child_count;
        hc->home_node->child_cap   = hc->orig_child_cap;
        hc->home_node->entries     = hc->orig_entries;
        hc->home_node->entry_count = hc->orig_entry_count;
        hc->home_node->entry_cap   = hc->orig_entry_cap;
        hc->home_node = NULL;
    }
}

static void restore_all_seh(void)
{
    __try {
        if (g.home_makeup_node) {
            g.home_makeup_node->children    = g.orig_home_children;
            g.home_makeup_node->child_count = g.orig_home_child_count;
            g.home_makeup_node->child_cap   = g.orig_home_child_cap;
            g.home_makeup_node->entries     = g.orig_home_entries;
            g.home_makeup_node->entry_count = g.orig_home_entry_count;
            g.home_makeup_node->entry_cap   = g.orig_home_entry_cap;
            g.home_makeup_node = NULL;
        }
        restore_hair_category(&g.lucia_hair);
        restore_hair_category(&g.jason_hair);
        restore_hair_category(&g.jason_facial);
        for (uint32_t i = 0; i < g.patched_cost_count; ++i) {
            cost_backup_t *b = &g.cost_backups[i];
            if (b->rec) {
                *(uint8_t **)(b->rec + 0x18) = b->orig_costs;
                *(uint16_t *)(b->rec + 0x20) = b->orig_count;
                *(uint16_t *)(b->rec + 0x22) = b->orig_cap;
            }
        }
        g.patched_cost_count = 0;
        g.curr_pool_count    = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static int is_mag_makeup_item(uint32_t h)
{
    if (h == 0) return 0;
    for (uint32_t i = 0; i < g.mag_count; ++i) {
        if (g.mag_hashes[i] == h) return 1;
    }
    return 0;
}

static int is_all_mode_hair_item(uint32_t h)
{
    if (h == 0 || g.cfg_hair_mode != SALON_MODE_ALL) return 0;
    for (uint32_t i = 0; i < g.lucia_hair.item_count; ++i) {
        if (g.lucia_hair.items[i].hash == h) return 1;
    }
    for (uint32_t i = 0; i < g.jason_hair.item_count; ++i) {
        if (g.jason_hair.items[i].hash == h) return 1;
    }
    for (uint32_t i = 0; i < g.jason_facial.item_count; ++i) {
        if (g.jason_facial.items[i].hash == h) return 1;
    }
    return 0;
}

static void detour_unlock_passthrough(rage_native_ctx_t *ctx)
{
    ensure_patched();
    if (g.orig_unlock) g.orig_unlock(ctx);
    if (GetTickCount64() <= g.mirror_menu_until && ctx && ctx->args && ctx->arg_count >= 1 && ctx->ret) {
        uint32_t h = (uint32_t)ctx->args[0];
        if ((g.cfg_makeup_mode == SALON_MODE_ALL && is_mag_makeup_item(h)) ||
            is_all_mode_hair_item(h)) {
            *(uint32_t *)ctx->ret = 1;
        }
    }
}

static void detour_inv_get_guid(rage_native_ctx_t *ctx)
{
    uint32_t inv_id    = 0;
    uint32_t item_hash = 0;
    uint32_t slot_hash = 0;
    if (ctx && ctx->args && ctx->arg_count >= 4) {
        inv_id    = (uint32_t)ctx->args[0];
        item_hash = (uint32_t)ctx->args[2];
        slot_hash = (uint32_t)ctx->args[3];
        if (slot_hash == SLOT_MAKEUP_INV) {
            g.mirror_menu_until = GetTickCount64() + 2000ull;
        } else if (slot_hash == SLOT_HAIR_INV && g.hair_menu_until != 0) {
            g.hair_menu_until = GetTickCount64() + 2000ull;
        }
    }

    if (g.orig_inv_get_guid) g.orig_inv_get_guid(ctx);

    if (ctx && ctx->ret && (*(const uint32_t *)ctx->ret) != 0) {
        if (inv_id == INV_ID_LUCIA) {
            if (slot_hash == SLOT_MAKEUP_INV) {
                unlock_salon_makeup_if_needed(item_hash);
            } else if (slot_hash == SLOT_HAIR_INV) {
                unlock_hair_category_if_needed(&g.lucia_hair, item_hash);
            }
        } else if (inv_id == INV_ID_JASON) {
            if (slot_hash == SLOT_HAIR_INV) {
                unlock_hair_category_if_needed(&g.jason_hair, item_hash);
            } else if (slot_hash != 0xE99F1E83u) {
                unlock_hair_category_if_needed(&g.jason_facial, item_hash);
            }
        }
    }
}

static const char *lookup_item_name(uint32_t item_hash)
{
    uint32_t lo = 0, hi = ITEM_NAMES_COUNT;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t h = g_item_names[mid].hash;
        if (h < item_hash) lo = mid + 1;
        else hi = mid;
    }
    if (lo < ITEM_NAMES_COUNT && g_item_names[lo].hash == item_hash) {
        return g_item_names[lo].name;
    }
    return NULL;
}

static int list_title_status(const unlockable_item_t *items, uint32_t count, const char *title)
{
    int match = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const char *nm = lookup_item_name(items[i].hash);
        if (nm && strcmp(nm, title) == 0) {
            if (items[i].owned) return 2;
            match = 1;
        }
    }
    return match;
}

static int classify_salon_title(const char *title)
{
    if (!title || !title[0]) return 0;
    int best = 0;
    if (g.active_salon_cat == CATALOG_SALON) {
        if (g.cfg_makeup_mode == SALON_MODE_EARNED) {
            int s = list_title_status(g.salon_makeup, g.salon_makeup_count, title);
            if (s > best) best = s;
        }
        if (g.cfg_hair_mode == SALON_MODE_EARNED) {
            int s = list_title_status(g.lucia_hair.items, g.lucia_hair.item_count, title);
            if (s > best) best = s;
        }
    } else if (g.active_salon_cat == CATALOG_BARBER && g.cfg_hair_mode == SALON_MODE_EARNED) {
        int s1 = list_title_status(g.jason_hair.items, g.jason_hair.item_count, title);
        int s2 = list_title_status(g.jason_facial.items, g.jason_facial.item_count, title);
        if (s1 > best) best = s1;
        if (s2 > best) best = s2;
    }
    return best;
}

static const char *detour_ctext_get(void *out_ctx, uint32_t label_hash, uint8_t flag)
{
    if (label_hash == LABEL_HAIR_TOO_SHORT) {
        return "Current hair is too short (visit a salon for extensions)";
    }
    const char *res = g.orig_ctext_get ? g.orig_ctext_get(out_ctx, label_hash, flag) : NULL;
    ULONGLONG now = GetTickCount64();
    if (res && res[0] && now <= g.salon_menu_until && strlen(res) < 112) {
        int st = classify_salon_title(res);
        if (st > 0) {
            g.salon_menu_until = now + 10000ull;
            if (st == 2) {
                static char s_owned_bufs[8][128];
                static LONG s_owned_idx = 0;
                LONG idx = InterlockedIncrement(&s_owned_idx) & 7;
                snprintf(s_owned_bufs[idx], sizeof(s_owned_bufs[idx]), "%s (Owned)", res);
                return s_owned_bufs[idx];
            }
        }
    }
    return res;
}

static void wrap_mag_unlock(rage_native_ctx_t *ctx, native_handler_fn orig)
{
    if (orig) orig(ctx);
    if (GetTickCount64() <= g.mirror_menu_until && ctx && ctx->args && ctx->arg_count >= 1 && ctx->ret) {
        uint32_t h = (uint32_t)ctx->args[0];
        if ((g.cfg_makeup_mode == SALON_MODE_ALL && is_mag_makeup_item(h)) ||
            is_all_mode_hair_item(h)) {
            *(uint32_t *)ctx->ret = 1;
        }
    }
}

static void detour_unlock_visible(rage_native_ctx_t *ctx)
{
    wrap_mag_unlock(ctx, g.orig_unlock_visible);
}

static void detour_unlock_flag(rage_native_ctx_t *ctx)
{
    wrap_mag_unlock(ctx, g.orig_unlock_flag);
}

static void detour_get_item_set_entries(rage_native_ctx_t *ctx)
{
    ensure_patched();
    if (ctx && ctx->args && ctx->arg_count >= 1) {
        uint32_t cat = (uint32_t)ctx->args[0];
        uint32_t set = (ctx->arg_count >= 2) ? (uint32_t)ctx->args[1] : 0;
        if (cat == CATALOG_HOME_MIRROR || cat == CATALOG_SALON ||
            cat == CATALOG_JASON_MIRROR || cat == CATALOG_BARBER) {
            g.mirror_menu_until = GetTickCount64() + 2000ull;
            if (cat == CATALOG_SALON || cat == CATALOG_BARBER) {
                g.salon_menu_until = GetTickCount64() + 10000ull;
                g.active_salon_cat = cat;
            } else {
                g.salon_menu_until = 0;
            }
            if ((cat == CATALOG_HOME_MIRROR || cat == CATALOG_JASON_MIRROR) &&
                (set == SET_HAIR_STYLES || set == SET_FACIAL_HAIR)) {
                g.hair_menu_until = GetTickCount64() + 2000ull;
            }
        }
    }
    if (g.orig_set_entries) g.orig_set_entries(ctx);
}

static void install_one(
    const vise_host_api_v1 *host, int idx, const char *name, uint64_t rva,
    void *detour, void **out_orig, const uint8_t *exp)
{
    vise_hook_desc_v1 d;
    memset(&d, 0, sizeof(d));
    d.size         = sizeof(d);
    d.target_rva   = rva;
    d.detour       = detour;
    d.original     = out_orig;
    d.expected     = exp;
    d.expected_len = 13;
    vise_status_t st = host->register_hook(host->ctx, &d, &g.hooks[idx]);
    char msg[160];
    snprintf(msg, sizeof(msg), "hook %-22s -> %s", name, vise_status_name(st));
    log_line(msg);
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    if (!host || host->abi_major != VISE_ABI_MAJOR || host->abi_minor < 6)
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->register_hook || !host->target_image)
        return VISE_ERR_INVALID_ARG;
    if (g.host)
        return VISE_ERR_ALREADY_REGISTERED;

    InitializeCriticalSection(&g.cs);
    init_paths_and_log();
    load_or_create_config();
    load_unlocked_file();

    vise_target_image_info_v1 img;
    memset(&img, 0, sizeof(img));
    img.size = sizeof(img);
    if (host->target_image(host->ctx, &img) == VISE_OK)
        g.game_base = img.base_address;

    log_line("home-makeup v1.3.2 init");
    g.host = host;

    install_one(host, 0, "GET_ITEM_SET_ENTRIES", RVA_GET_ITEM_SET_ENTRIES, (void *)&detour_get_item_set_entries, (void **)&g.orig_set_entries,        EXP_PUSH3_SUB30);
    install_one(host, 1, "UNLOCK_IS_UNLOCKED",   RVA_UNLOCK_IS_UNLOCKED,   (void *)&detour_unlock_passthrough,   (void **)&g.orig_unlock,             EXP_PUSH2_SUB28);
    install_one(host, 2, "INV_GET_GUID",         RVA_INV_GET_GUID,         (void *)&detour_inv_get_guid,         (void **)&g.orig_inv_get_guid,       EXP_PUSH2_SUB28);
    install_one(host, 3, "REMOVE_SINGLE_ITEM",   RVA_REMOVE_SINGLE_ITEM,   (void *)&detour_remove_single,        (void **)&g.orig_remove_single,      EXP_REMOVE_SINGLE);
    install_one(host, 4, "EXEC_INV_TX",          RVA_EXEC_INV_TX,          (void *)&detour_exec_tx,              (void **)&g.orig_exec_tx,            EXP_EXEC_TX);
    install_one(host, 5, "REMOVE_GROOM_ITEM",    RVA_REMOVE_GROOM_ITEM,    (void *)&detour_remove_groom,         (void **)&g.orig_remove_groom,       EXP_REMOVE_GROOM);
    install_one(host, 6, "REM_OUTFIT_TAG",       RVA_REM_OUTFIT_TAG,       (void *)&detour_rem_outfit_tag,       (void **)&g.orig_rem_outfit_tag,     EXP_PUSH2_SUB28);
    install_one(host, 7, "REM_OUTFIT_TAG_VAL",   RVA_REM_OUTFIT_TAG_VAL,   (void *)&detour_rem_outfit_tag_val,   (void **)&g.orig_rem_outfit_tag_val, EXP_PUSH2_SUB28);
    install_one(host, 8, "CTEXT_GET",            RVA_CTEXT_GET,            (void *)&detour_ctext_get,            (void **)&g.orig_ctext_get,          EXP_CTEXT_GET);
    install_one(host, 9, "UNLOCK_IS_VISIBLE",    RVA_UNLOCK_IS_VISIBLE,    (void *)&detour_unlock_visible,       (void **)&g.orig_unlock_visible,     EXP_PUSH2_SUB28);
    install_one(host, 10,"UNLOCK_IS_FLAG_SET",   RVA_UNLOCK_IS_FLAG_SET,   (void *)&detour_unlock_flag,          (void **)&g.orig_unlock_flag,        EXP_PUSH2_SUB28);

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, 6,
        sview("Home Makeup & Hair"), sview("1.3.2"), sview("custom")
    };
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g.host || host != g.host) return;
    EnterCriticalSection(&g.cs);
    restore_all_seh();
    log_line("home-makeup v1.3.2 shutdown");
    if (g.log_file) { fclose(g.log_file); g.log_file = NULL; }
    LeaveCriticalSection(&g.cs);
    DeleteCriticalSection(&g.cs);
    g.host = NULL;
}
