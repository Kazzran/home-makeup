#include <vise.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Home Makeup (.asi) v1.1.0
 *
 * 1. Converts Lucia's Home Mirror "Freshen Up -> Makeup" (catalog 0xF5244559,
 *    set 0x114C7BD5) into two native submenus matching the Salon:
 *      - Styles (0x77101E3F metadata): Home's 3 default styles + any unlocked
 *        Salon makeup styles (when salon_styles = earned or all).
 *      - Magazine Styles (0x6EA386E6): dynamically unlocked via UNLOCK_IS_UNLOCKED.
 * 2. Grants Magazine Styles and unlocked Salon Styles the native Home Free
 *    acquire cost (0x3B79583B) while scaling Salon prices (0xC96FEC6B) in
 *    earned mode (default: 300% to buy/unlock permanently, 50% convenience
 *    fee to reapply an already-owned style at a salon).
 * 3. Intercepts sink "Freshen up" makeup removal across both the ped/outfit
 *    collection layer (0x02777040 / 0x03E8F170 / 0x03E8F110) and Lucia's
 *    inventory (0x0114A5A0 + 0x00DAAC10), preserving her worn makeup and
 *    resetting its degradation state to Stage 0 (0x44E21C90 = freshly applied)
 *    while still letting dirt, blood, sweat, and wetness wash off normally.
 */

typedef struct rage_native_ctx {
    uint64_t *args;      /* +0x00 */
    uint64_t *ret;       /* +0x08 */
    int32_t   arg_count; /* +0x10 */
} rage_native_ctx_t;

typedef struct item_set_node {
    uint32_t               hash;        /* +0x00 */
    uint8_t                pad0[0x14];  /* +0x04 */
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

typedef struct salon_item_info {
    uint32_t hash;
    uint8_t  catalog_entry[24];
    uint8_t *cost_rec;
    uint8_t *orig_costs;
    uint16_t orig_count;
    uint16_t orig_cap;
    uint32_t base_price;
    uint32_t curr_hash;
    uint32_t cost_slot;
    int      has_salon_cost;
    int      owned;
} salon_item_info_t;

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

/* GTA VI Xbox Series 1.0.2.1 RVAs */
#define RVA_GET_ITEM_SET_ENTRIES    0x03E8DA00ull
#define RVA_UNLOCK_IS_UNLOCKED      0x044CB870ull
#define RVA_INV_GET_GUID            0x03E8A200ull
#define RVA_REMOVE_SINGLE_ITEM      0x0114A5A0ull
#define RVA_EXEC_INV_TX             0x00DAAC10ull
#define RVA_REMOVE_GROOM_ITEM       0x02777040ull
#define RVA_REM_OUTFIT_TAG          0x03E8F170ull
#define RVA_REM_OUTFIT_TAG_VAL      0x03E8F110ull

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
#define SET_HOME_MAKEUP             0x114C7BD5u
#define SET_SALON_MAKEUP_STYLES     0x77101E3Fu
#define COST_TYPE_HOME_FREE         0x3B79583Bu
#define COST_TYPE_SALON             0xC96FEC6Bu
#define CURRENCY_CASH               0x7C407083u

#define PERSCHAR_LUCIA              0xD058819Fu
#define INV_ID_LUCIA                0xC0000002u
#define SLOT_MAKEUP_INV             0xD1845892u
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
#define MAX_SALON_ITEMS             128u
#define MAX_HOME_STYLE_ENTRIES      160u
#define MAX_ALL_MAKEUP_ITEMS        1024u
#define MAX_COSTS_PER_ITEM          8u
#define MAX_COST_SLOTS              (MAX_MAG_ITEMS + MAX_SALON_ITEMS)
#define MAX_HOME_CHILDREN           16u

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

static struct {
    const vise_host_api_v1 *host;
    uint64_t game_base;
    vise_handle_t hooks[8];

    native_handler_fn     orig_set_entries;
    native_handler_fn     orig_unlock;
    native_handler_fn     orig_inv_get_guid;
    remove_single_item_fn orig_remove_single;
    exec_inv_tx_fn        orig_exec_tx;
    remove_groom_item_fn  orig_remove_groom;
    native_handler_fn     orig_rem_outfit_tag;
    native_handler_fn     orig_rem_outfit_tag_val;

    CRITICAL_SECTION cs;
    FILE *log_file;
    char  plugin_dir[MAX_PATH];
    char  ini_path[MAX_PATH];
    char  unlock_path[MAX_PATH];

    /* Config (home-makeup.ini) */
    salon_mode_t cfg_salon_mode;
    uint32_t     cfg_unlock_pct;
    uint32_t     cfg_reapply_pct;

    volatile LONG patched;

    /* Catalog tree backup for clean shutdown restore */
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

    /* Home Free cost template (0x3B79583B) */
    uint8_t home_cost_def[COST_DEF_STRIDE];
    int     has_home_cost_def;

    /* Magazine items (for Home Free acquire-cost patch) */
    item_set_node_t *mag_node;
    uint32_t         mag_count;
    uint32_t         mag_hashes[MAX_MAG_ITEMS];

    /* Salon items (for earned/all home unlock + price scaling) */
    uint32_t          salon_count;
    salon_item_info_t salon_items[MAX_SALON_ITEMS];
    uint32_t          preloaded_unlock_count;
    uint32_t          preloaded_unlocks[MAX_SALON_ITEMS];

    /* Complete set of all makeup item hashes (home + salon + magazine + sub-layers) */
    uint32_t all_makeup_count;
    uint32_t all_makeup_hashes[MAX_ALL_MAKEUP_ITEMS];

    /* AcquireCost backups & private pools for clean shutdown restore */
    uint32_t      patched_cost_count;
    cost_backup_t cost_backups[MAX_COST_SLOTS];
    uint8_t       cost_pools[MAX_COST_SLOTS][MAX_COSTS_PER_ITEM * COST_DEF_STRIDE];
    uint32_t      curr_pools[MAX_SALON_ITEMS][2];

    volatile ULONGLONG block_fallback_until;
    volatile ULONGLONG mirror_menu_until;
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

static void load_or_create_config(void)
{
    g.cfg_salon_mode  = SALON_MODE_EARNED;
    g.cfg_unlock_pct  = 300u;
    g.cfg_reapply_pct = 50u;

    if (!g.ini_path[0]) return;

    FILE *f = fopen(g.ini_path, "r");
    if (!f) {
        FILE *wf = fopen(g.ini_path, "w");
        if (wf) {
            fprintf(wf,
                    "; Home Makeup v1.1.0 configuration\n"
                    ";\n"
                    "; salon_styles:\n"
                    ";   earned - Buy a makeup style at any salon to unlock it permanently at home\n"
                    ";   all    - Unlock all salon makeup styles at home immediately (vanilla salon prices)\n"
                    ";   off    - Vanilla home defaults + collected magazines only (vanilla salon prices)\n"
                    "salon_styles=earned\n"
                    "\n"
                    "; Salon price percentage for UNOWNED styles in 'earned' mode (default: 300 = 3x base price)\n"
                    "salon_unlock_price_percent=300\n"
                    "\n"
                    "; Salon price percentage for ALREADY OWNED styles in 'earned' mode (default: 50 = 50%% convenience fee)\n"
                    "salon_reapply_price_percent=50\n");
            fclose(wf);
        }
        return;
    }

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
            if (_stricmp(val, "off") == 0)         g.cfg_salon_mode = SALON_MODE_OFF;
            else if (_stricmp(val, "all") == 0)    g.cfg_salon_mode = SALON_MODE_ALL;
            else                                    g.cfg_salon_mode = SALON_MODE_EARNED;
        } else if (_stricmp(key, "salon_unlock_price_percent") == 0) {
            long v = strtol(val, NULL, 10);
            if (v >= 100 && v <= 1000) g.cfg_unlock_pct = (uint32_t)v;
        } else if (_stricmp(key, "salon_reapply_price_percent") == 0) {
            long v = strtol(val, NULL, 10);
            if (v >= 0 && v <= 500) g.cfg_reapply_pct = (uint32_t)v;
        }
    }
    fclose(f);
}

static void load_unlocked_file(void)
{
    g.preloaded_unlock_count = 0;
    if (!g.unlock_path[0]) return;
    FILE *f = fopen(g.unlock_path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f) && g.preloaded_unlock_count < MAX_SALON_ITEMS) {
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

static void save_unlocked_file(void)
{
    if (!g.unlock_path[0]) return;
    FILE *f = fopen(g.unlock_path, "w");
    if (!f) return;
    fprintf(f, "# Unlocked Salon makeup styles for Home Makeup (one hex hash per line)\n");
    for (uint32_t i = 0; i < g.salon_count; ++i) {
        if (g.salon_items[i].owned) {
            fprintf(f, "0x%08X\n", g.salon_items[i].hash);
        }
    }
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
    if (base_price == 0) return 0;
    if (pct == 0) return 0;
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

        /* Expand each makeup bundle into all its visual sub-component hashes (eyeliner, mascara, lipstick, blush, etc.) */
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

/* Rebuild the Home Mirror "Styles" entry list: 3 Home defaults + any owned Salon styles */
static void rebuild_home_styles_list(void)
{
    if (!g.home_makeup_node || !g.orig_home_entries) return;
    uint16_t out_cnt = 0;

    uint16_t def_cnt = g.orig_home_entry_count;
    if (def_cnt > MAX_HOME_STYLE_ENTRIES) def_cnt = MAX_HOME_STYLE_ENTRIES;
    memcpy(g.home_styles_buf, g.orig_home_entries, (size_t)def_cnt * ENTRY_STRIDE);
    out_cnt = def_cnt;

    if (g.cfg_salon_mode != SALON_MODE_OFF) {
        for (uint32_t i = 0; i < g.salon_count && out_cnt < MAX_HOME_STYLE_ENTRIES; ++i) {
            if (!g.salon_items[i].owned) continue;
            /* Avoid duplicates if any salon hash overlaps a home default */
            int dup = 0;
            for (uint16_t j = 0; j < out_cnt; ++j) {
                uint32_t eh = 0;
                memcpy(&eh, g.home_styles_buf + (size_t)j * ENTRY_STRIDE, 4);
                if (eh == g.salon_items[i].hash) { dup = 1; break; }
            }
            if (dup) continue;
            memcpy(g.home_styles_buf + (size_t)out_cnt * ENTRY_STRIDE,
                   g.salon_items[i].catalog_entry, ENTRY_STRIDE);
            ++out_cnt;
        }
    }

    g.home_default_node.entries     = g.home_styles_buf;
    g.home_default_node.entry_count = out_cnt;
    g.home_default_node.entry_cap   = MAX_HOME_STYLE_ENTRIES;
}

/* Apply current ownership & pricing state for a single Salon item in AcquireCostMgr */
static void update_salon_item_cost_seh(uint32_t idx)
{
    if (idx >= g.salon_count) return;
    salon_item_info_t *si = &g.salon_items[idx];
    if (!si->cost_rec || si->cost_slot >= MAX_COST_SLOTS) return;

    __try {
        uint8_t *pool = g.cost_pools[si->cost_slot];
        uint16_t out_cnt = 0;

        /* Prepend Home Free acquire cost when owned */
        if (si->owned && g.has_home_cost_def) {
            memcpy(pool, g.home_cost_def, COST_DEF_STRIDE);
            out_cnt = 1;
        }

        /* Copy original acquire costs, scaling the Salon cash price if in earned mode */
        uint32_t target_price = si->base_price;
        if (g.cfg_salon_mode == SALON_MODE_EARNED && si->has_salon_cost) {
            target_price = si->owned
                ? scale_price(si->base_price, g.cfg_reapply_pct)
                : scale_price(si->base_price, g.cfg_unlock_pct);
        }

        for (uint16_t k = 0; k < si->orig_count && out_cnt < MAX_COSTS_PER_ITEM; ++k) {
            const uint8_t *src = si->orig_costs + (size_t)k * COST_DEF_STRIDE;
            uint32_t ctype = *(const uint32_t *)src;
            if (ctype == COST_TYPE_HOME_FREE && si->owned) continue; /* already prepended */

            uint8_t *dst = pool + (size_t)out_cnt * COST_DEF_STRIDE;
            memcpy(dst, src, COST_DEF_STRIDE);

            if (ctype == COST_TYPE_SALON && si->has_salon_cost && g.cfg_salon_mode == SALON_MODE_EARNED) {
                g.curr_pools[idx][0] = si->curr_hash;
                g.curr_pools[idx][1] = target_price;
                *(uint32_t **)(dst + 0x10) = g.curr_pools[idx];
                *(uint16_t *)(dst + 0x18)  = 1;
                *(uint16_t *)(dst + 0x1A)  = 1;
            }
            ++out_cnt;
        }

        *(uint8_t **)(si->cost_rec + 0x18) = pool;
        *(uint16_t *)(si->cost_rec + 0x20) = out_cnt;
        *(uint16_t *)(si->cost_rec + 0x22) = out_cnt;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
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

        /* 1. Magazine items: prepend Home Free (0x3B79583B), keep vanilla Salon price */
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

        char msg[224];
        snprintf(msg, sizeof(msg),
                 "Patched Home Free acquire cost (0x3B79583B) onto %u/%u magazine makeup items",
                 mag_patched, g.mag_count);
        log_line(msg);

        /* 2. Salon items: set up backups, price scaling (earned mode), and Home Free for owned items */
        if (g.cfg_salon_mode != SALON_MODE_OFF) {
            uint32_t salon_patched = 0, salon_owned = 0;
            for (uint32_t i = 0; i < g.salon_count && g.patched_cost_count < MAX_COST_SLOTS; ++i) {
                salon_item_info_t *si = &g.salon_items[i];
                uint8_t *rec = find_cost_record(arr, count, si->hash);
                if (!rec) continue;

                uint8_t *orig_costs = *(uint8_t **)(rec + 0x18);
                uint16_t orig_cnt   = *(const uint16_t *)(rec + 0x20);
                uint16_t orig_cap   = *(const uint16_t *)(rec + 0x22);
                if (!orig_costs || orig_cnt == 0 || orig_cnt >= MAX_COSTS_PER_ITEM) continue;

                si->cost_rec   = rec;
                si->orig_costs = orig_costs;
                si->orig_count = orig_cnt;
                si->orig_cap   = orig_cap;
                si->has_salon_cost = 0;
                si->base_price = 0;
                si->curr_hash  = CURRENCY_CASH;

                for (uint16_t k = 0; k < orig_cnt; ++k) {
                    const uint8_t *cd = orig_costs + (size_t)k * COST_DEF_STRIDE;
                    if (*(const uint32_t *)cd == COST_TYPE_SALON) {
                        const uint32_t *curr = *(const uint32_t *const *)(cd + 0x10);
                        uint16_t ccnt = *(const uint16_t *)(cd + 0x18);
                        if (curr && ccnt >= 1) {
                            si->curr_hash      = curr[0];
                            si->base_price     = curr[1];
                            si->has_salon_cost = 1;
                        }
                        break;
                    }
                }

                uint32_t slot = g.patched_cost_count++;
                si->cost_slot = slot;
                g.cost_backups[slot].rec        = rec;
                g.cost_backups[slot].orig_costs = orig_costs;
                g.cost_backups[slot].orig_count = orig_cnt;
                g.cost_backups[slot].orig_cap   = orig_cap;

                update_salon_item_cost_seh(i);
                ++salon_patched;
                if (si->owned) ++salon_owned;
            }

            snprintf(msg, sizeof(msg),
                     "Salon styles mode=%s: %u/%u patched (%u owned at home; unlock=%u%%, reapply=%u%%)",
                     g.cfg_salon_mode == SALON_MODE_ALL ? "all" : "earned",
                     salon_patched, g.salon_count, salon_owned,
                     g.cfg_unlock_pct, g.cfg_reapply_pct);
            log_line(msg);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_line("patch_acquire_costs: SEH exception caught safely");
    }
}

static void unlock_salon_style_if_needed(uint32_t item_hash)
{
    if (g.cfg_salon_mode != SALON_MODE_EARNED || item_hash == 0) return;

    EnterCriticalSection(&g.cs);
    for (uint32_t i = 0; i < g.salon_count; ++i) {
        salon_item_info_t *si = &g.salon_items[i];
        if (si->hash == item_hash) {
            if (!si->owned) {
                si->owned = 1;
                update_salon_item_cost_seh(i);
                rebuild_home_styles_list();
                save_unlocked_file();

                uint32_t old_p = scale_price(si->base_price, g.cfg_unlock_pct);
                uint32_t new_p = scale_price(si->base_price, g.cfg_reapply_pct);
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

        item_set_node_t *home_makeup  = NULL;
        item_set_node_t *salon_mag    = NULL;
        item_set_node_t *salon_styles = NULL;

        for (uint16_t c = 0; c < cat_count; ++c) {
            const uint8_t *cat = catalogs + (size_t)c * CATALOG_ENTRY_STRIDE;
            uint32_t cat_hash  = *(const uint32_t *)(cat + 0x00);
            item_set_node_t *const *roots = *(item_set_node_t *const *const *)(cat + 0x08);
            uint16_t root_count = *(const uint16_t *)(cat + 0x10);
            if (!roots || root_count == 0 || root_count > 512) continue;

            if (cat_hash == CATALOG_HOME_MIRROR && !home_makeup) {
                for (uint16_t r = 0; r < root_count && !home_makeup; ++r)
                    home_makeup = find_node_by_hash(roots[r], SET_HOME_MAKEUP, 0);
            } else if (cat_hash == CATALOG_SALON) {
                for (uint16_t r = 0; r < root_count; ++r) {
                    if (!salon_mag)    salon_mag    = find_mag_node(roots[r], 0);
                    if (!salon_styles) salon_styles = find_node_by_hash(roots[r], SET_SALON_MAKEUP_STYLES, 0);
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
        g.salon_count = 0;
        if (salon_styles->entries && salon_styles->entry_count > 0) {
            uint16_t sc = salon_styles->entry_count;
            if (sc > MAX_SALON_ITEMS) sc = MAX_SALON_ITEMS;
            for (uint16_t i = 0; i < sc; ++i) {
                const uint8_t *ent = salon_styles->entries + (size_t)i * ENTRY_STRIDE;
                uint32_t h = 0;
                memcpy(&h, ent, 4);
                if (h == 0) continue;
                salon_item_info_t *si = &g.salon_items[g.salon_count++];
                memset(si, 0, sizeof(*si));
                si->hash = h;
                memcpy(si->catalog_entry, ent, ENTRY_STRIDE);
                si->cost_slot = MAX_COST_SLOTS;
                if (g.cfg_salon_mode == SALON_MODE_ALL) {
                    si->owned = 1;
                } else if (g.cfg_salon_mode == SALON_MODE_EARNED) {
                    si->owned = is_preloaded_unlock(h);
                }
            }
        }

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
            rebuild_home_styles_list();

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
                     "Converted Home Makeup into 2 submenus (%u styles + %u magazine; %u total makeup hashes tracked)",
                     (unsigned)g.home_default_node.entry_count, (unsigned)g.mag_count, (unsigned)g.all_makeup_count);
            log_line(msg);
        }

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

    /* Do not interfere while inside Mirror or Salon UI */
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
        for (uint32_t i = 0; i < g.patched_cost_count; ++i) {
            cost_backup_t *b = &g.cost_backups[i];
            if (b->rec) {
                *(uint8_t **)(b->rec + 0x18) = b->orig_costs;
                *(uint16_t *)(b->rec + 0x20) = b->orig_count;
                *(uint16_t *)(b->rec + 0x22) = b->orig_cap;
            }
        }
        g.patched_cost_count = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void detour_unlock_passthrough(rage_native_ctx_t *ctx)
{
    ensure_patched();
    if (g.orig_unlock) g.orig_unlock(ctx);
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
            g.mirror_menu_until = GetTickCount64() + 6000ull;
        }
    }

    if (g.orig_inv_get_guid) g.orig_inv_get_guid(ctx);

    if (inv_id == INV_ID_LUCIA && slot_hash == SLOT_MAKEUP_INV &&
        ctx && ctx->ret && (*(const uint32_t *)ctx->ret) != 0) {
        unlock_salon_style_if_needed(item_hash);
    }
}

static void detour_get_item_set_entries(rage_native_ctx_t *ctx)
{
    ensure_patched();
    if (ctx && ctx->args && ctx->arg_count >= 1) {
        uint32_t cat = (uint32_t)ctx->args[0];
        if (cat == CATALOG_HOME_MIRROR || cat == CATALOG_SALON) {
            g.mirror_menu_until = GetTickCount64() + 6000ull;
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

    log_line("home-makeup v1.1.0 init");
    g.host = host;

    install_one(host, 0, "GET_ITEM_SET_ENTRIES", RVA_GET_ITEM_SET_ENTRIES, (void *)&detour_get_item_set_entries, (void **)&g.orig_set_entries,        EXP_PUSH3_SUB30);
    install_one(host, 1, "UNLOCK_IS_UNLOCKED",   RVA_UNLOCK_IS_UNLOCKED,   (void *)&detour_unlock_passthrough,   (void **)&g.orig_unlock,             EXP_PUSH2_SUB28);
    install_one(host, 2, "INV_GET_GUID",         RVA_INV_GET_GUID,         (void *)&detour_inv_get_guid,         (void **)&g.orig_inv_get_guid,       EXP_PUSH2_SUB28);
    install_one(host, 3, "REMOVE_SINGLE_ITEM",   RVA_REMOVE_SINGLE_ITEM,   (void *)&detour_remove_single,        (void **)&g.orig_remove_single,      EXP_REMOVE_SINGLE);
    install_one(host, 4, "EXEC_INV_TX",          RVA_EXEC_INV_TX,          (void *)&detour_exec_tx,              (void **)&g.orig_exec_tx,            EXP_EXEC_TX);
    install_one(host, 5, "REMOVE_GROOM_ITEM",    RVA_REMOVE_GROOM_ITEM,    (void *)&detour_remove_groom,         (void **)&g.orig_remove_groom,       EXP_REMOVE_GROOM);
    install_one(host, 6, "REM_OUTFIT_TAG",       RVA_REM_OUTFIT_TAG,       (void *)&detour_rem_outfit_tag,       (void **)&g.orig_rem_outfit_tag,     EXP_PUSH2_SUB28);
    install_one(host, 7, "REM_OUTFIT_TAG_VAL",   RVA_REM_OUTFIT_TAG_VAL,   (void *)&detour_rem_outfit_tag_val,   (void **)&g.orig_rem_outfit_tag_val, EXP_PUSH2_SUB28);

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, 6,
        sview("Home Makeup"), sview("1.1.0"), sview("custom")
    };
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g.host || host != g.host) return;
    EnterCriticalSection(&g.cs);
    restore_all_seh();
    log_line("home-makeup v1.1.0 shutdown");
    if (g.log_file) { fclose(g.log_file); g.log_file = NULL; }
    LeaveCriticalSection(&g.cs);
    DeleteCriticalSection(&g.cs);
    g.host = NULL;
}
