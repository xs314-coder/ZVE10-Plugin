#include <assert.h>
#include "../src/zvp_lut.c"

static uint8_t v2[ZVP_LUT_BUNDLE_MAX_BYTES];
static zvp_lut_ctx_t lut;
static zvp_lut_cfg_disk_t normal, photo;
static uint8_t library[65536];
static size_t used;
static bool fail_write;
static int read_mock(const char *path, void *buf, size_t cap, size_t *size)
{
    if (!strcmp(path, ZVP_LUT_BUNDLE_PATH)) {
        *size = lut.ops.default_bundle_len;
        assert(*size <= cap);
        memcpy(buf, v2, *size);
        return 0;
    }
    if (!strcmp(path, PHOTO_STORE)) {
        if (!used) return -ENOENT;
        assert(cap >= used);
        *size = used;
        memcpy(buf, library, used);
        return 0;
    }
    if (!strcmp(path, PHOTO_LIBRARY)) return -ENOENT;
    assert(cap >= sizeof(photo));
    *size = sizeof(photo);
    memcpy(buf, !strcmp(path, ZVP_LUT_CFG_PATH) ? &normal : &photo, *size);
    return 0;
}

static int write_mock(const char *dir, const char *path, const void *buf, size_t size)
{
    assert(!strcmp(dir, ZVP_LUT_DIR_PATH));
    if (!strcmp(path, PHOTO_STORE)) {
        if (fail_write) return -EIO;
        assert(size <= sizeof(library));
        memcpy(library, buf, size);
        used = size;
        return 0;
    }
    assert(size == sizeof(photo));
    assert(!strcmp(path, ZVP_LUT_CFG_PATH) || !strcmp(path, "/setting/zvp/photo8.cfg"));
    memcpy(!strcmp(path, ZVP_LUT_CFG_PATH) ? &normal : &photo, buf, size);
    return 0;
}

static zvp_photo_file_t card[2];
static bool present[2];
static int fail_slot = -1, corrupt_slot = -1, writes;

static int card_slot(const char *path)
{
    if (!strcmp(path, "A:/ZVP/PRESET8.BIN")) return 0;
    assert(!strcmp(path, "A:/ZVP/PRESET8.BAK"));
    return 1;
}

static int card_read(const char *path, void *buf, size_t cap, size_t *n)
{
    int i = card_slot(path);
    if (!present[i]) return -ENOENT;
    assert(cap >= sizeof(card[i]));
    *n = sizeof(card[i]);
    memcpy(buf, &card[i], *n);
    return 0;
}

static int card_write(const char *dir, const char *path, const void *buf, size_t len)
{
    assert(!strcmp(dir, "A:/ZVP") && len == sizeof(card[0]));
    int i = card_slot(path);
    ++writes;
    present[i] = i != fail_slot;
    if (!present[i]) return -EIO;
    memcpy(&card[i], buf, len);
    if (i == corrupt_slot) card[i].crc ^= 1;
    return 0;
}

static void test_backup(void)
{
    zvp_photo_file_t saved, out;
    zvp_photo_io_t io = {card_read, card_write};
    assert(zvp_photo_read_backup(&lut, &io, &out, false) != 0);
    assert(!zvp_photo_backup(&lut, &io));
    saved = card[0];
    assert(!zvp_photo_backup(&lut, &io) && writes == 1);
    lut.adjust[1].strength10 = 4;
    fail_slot = 1;
    assert(zvp_photo_backup(&lut, &io) && !memcmp(&saved, &card[0], sizeof(saved)));
    fail_slot = -1;
    corrupt_slot = 1;
    assert(zvp_photo_backup(&lut, &io) && !memcmp(&saved, &card[0], sizeof(saved)));
    corrupt_slot = -1;
    fail_slot = 0;
    assert(zvp_photo_backup(&lut, &io) && !present[0]);
    assert(!zvp_photo_read_backup(&lut, &io, &out, true) && !memcmp(&saved, &out, sizeof(saved)));
    fail_slot = -1;
    corrupt_slot = 0;
    assert(zvp_photo_backup(&lut, &io) && !memcmp(&saved, &card[1], sizeof(saved)));
    assert(zvp_photo_read_backup(&lut, &io, &out, false) != 0);
    corrupt_slot = -1;
    assert(!zvp_photo_backup(&lut, &io));
    assert(!zvp_photo_read_backup(&lut, &io, &out, false) && out.slots[0].adjust.strength10 == 4);
    assert(!memcmp(&saved, &card[1], sizeof(saved)));
    card[0].crc ^= 1;
    card[1].crc ^= 1;
    int count = writes;
    assert(zvp_photo_backup(&lut, &io) && writes == count);
    puts("SD: write interruptions, corrupt readback, previous copy and double corruption passed");
}

int main(void)
{
    FILE *fp = fopen("assets/lut/zvp_default.zplook", "rb");
    assert(fp);
    size_t n = fread(v2, 1, sizeof(v2), fp);
    fclose(fp);
    zvp_lut_platform_ops_t ops = { .default_bundle_data = v2, .default_bundle_len = n,
        .read_file = read_mock, .atomic_write_file = write_mock };
    zvp_lut_init(&lut, &ops);
    assert(!zvp_lut_load_bundle_and_cfg(&lut));
    lut.adjust[1].strength10 = 3;
    assert(!save_cfg_to_disk(&lut));
    uint32_t before = normal.crc32;
    v2[n-1] ^= 1;
    assert(load_photo_bundle(&lut) != 0 && !lut.photo_mode);
    v2[n-1] ^= 1;
    assert(!load_photo_bundle(&lut) && lut.num_slots == 9 && lut.photo_mode);
    const int params[8][8] = {
        {7,0,-1,1,0,0,0,0}, {7,-1,-2,1,0,0,-1,0},
        {8,1,-2,0,1,0,0,1}, {7,0,-2,1,0,0,-1,0},
        {7,0,-1,1,0,0,0,0}, {8,1,-2,1,0,1,1,0},
        {9,1,-2,-1,0,0,1,0}, {7,-1,-2,1,1,0,-1,0}
    };
    const char *source[] = {"fuji-cc","fuji-astia","fuji-nc","fuji-eterna",
        "hasselblad-natural","ricoh-gr-pos","leica-m8","fuji-nn"};
    const char *mr[] = {"MR ", "关灯", "M2 ", "M3 ", "M4 ", "M4*", "M4*", "M2*"};
    for (unsigned s = 1; s <= 8; ++s) {
        assert(strstr(zvp_photo_hint(&lut, s), mr[s-1]));
        const size_t stride = ZVP_LUT_BUNDLE_ENTRY_V2;
        const uint8_t *src = v2 + ZVP_LUT_BUNDLE_HEADER;
        unsigned j = 0;
        while (j < rd_le32(v2+12) && strcmp((const char *)src, source[s-1])) {
            src += stride;
            ++j;
        }
        assert(j < rd_le32(v2+12));
        assert(!memcmp(src+112, lut.bundle_bytes+ZVP_LUT_BUNDLE_HEADER+(s-1)*stride+112, stride-116));
        const int *p = params[s-1];
        zvp_lut_adjust_t a = lut.adjust[s];
        assert(a.strength10 == p[0] && a.contrast == p[1] && a.highlights == p[2]);
        assert(a.shadows == p[3] && a.fade == p[4] && a.saturation == p[5]);
        assert(lut.sharpness[s] == p[6] && lut.grain[s] == p[7] && !lut.soft[s]);
        assert(!zvp_lut_slot_is_modified(&lut, s));
        assert(zvp_photo_hint(&lut, s) && !strncmp(lut.look_ids[s], "photo-", 6));
    }
    assert(!zvp_photo_hint(&lut, 0) && !zvp_photo_hint(&lut, 9));
    lut.active_sel = 3;
    lut.adjust[3].strength10 = 5;
    bool fav = false;
    assert(!zvp_lut_toggle_favorite(&lut, 3, &fav) && fav);
    assert(!save_cfg_to_disk(&lut) && normal.crc32 == before);
    assert(!zvp_lut_load_bundle_and_cfg(&lut) && !lut.photo_mode);
    assert(lut.adjust[1].strength10 == 3 && !lut.favorite_count);
    assert(!load_photo_bundle(&lut) && lut.active_sel == 3 && lut.favorite[3]);
    assert(lut.adjust[3].strength10 == 5 && lut.adjust[2].strength10 == 7);
    /* Return via the production path, with a stock selection (no hardware). */
    v2[n-1] ^= 1;
    assert(zvp_photo_toggle(&lut) != 0 && lut.photo_mode && lut.active_sel == 3);
    v2[n-1] ^= 1;
    assert(!zvp_photo_toggle(&lut) && !lut.photo_mode && lut.active_sel == 0);
    assert(lut.adjust[1].strength10 == 3 && !lut.favorite_count && normal.crc32 == before);
    assert(!load_photo_bundle(&lut));
    assert(lut.active_sel == 3 && lut.photo_order[4] == 3);
    assert(strstr(zvp_photo_hint(&lut, 2), "1/250") && !strstr(zvp_photo_hint(&lut, 2), "TTL"));
    assert(!zvp_photo_manage(&lut, PHOTO_RENAME, "Night-1", 0));
    assert(!zvp_photo_manage(&lut, PHOTO_UP, NULL, 0));
    assert(lut.photo_order[3] == 3 && lut.photo_order[4] == 6);
    assert(!load_photo_bundle(&lut) && !strcmp(lut.look_names[3], "Night-1"));
    assert(lut.photo_order[3] == 3 && lut.favorite[3] && lut.adjust[3].strength10 == 5);
    fail_write = true;
    assert(zvp_photo_manage(&lut, PHOTO_DOWN, NULL, 0) != 0 && lut.photo_order[3] == 3);
    fail_write = false;
    assert(zvp_photo_manage(&lut, PHOTO_DELETE, NULL, 0) != 0);
    assert(zvp_photo_manage(&lut, PHOTO_RENAME, "", 0) != 0);
    assert(!zvp_photo_manage(&lut, PHOTO_DOWN, NULL, 0));
    assert(lut.photo_order[4] == 3 && normal.crc32 == before);
    const uint8_t expected[] = {1,5,2,6,3,4,7,8};
    assert(!memcmp(lut.photo_order, expected, sizeof(expected)));
    assert(!zvp_photo_manage(&lut, PHOTO_TOP, NULL, 0));
    assert(lut.photo_order[0] == 3 && lut.photo_order[1] == 1);
    assert(!zvp_photo_manage(&lut, PHOTO_LOCK, NULL, 0));
    assert(!load_photo_bundle(&lut) && lut.num_slots == 9 && zvp_photo_locked(&lut, 3));
    assert(zvp_lut_set_param_value(&lut, ZVP_LUT_PARAM_GRAIN, 2) == -EPERM);
    assert(zvp_lut_reset_current_adjust(&lut, true) == -EPERM);
    assert(zvp_lut_reset_fine_tune_draft(&lut) == -EPERM);
    assert(zvp_photo_manage(&lut, PHOTO_RENAME, "Oops", 0) == -EPERM);
    assert(lut.adjust[3].strength10 == 5 && !zvp_photo_locked(&lut, 2));
    zvp_photo_file_t backup;
    assert(!zvp_photo_pack(&lut, &backup));
    assert(!zvp_photo_manage(&lut, PHOTO_LOCK, NULL, 0));
    assert(!zvp_photo_manage(&lut, PHOTO_RENAME, "New", 0));
    backup.order[0] ^= 1;
    assert(zvp_photo_restore(&lut, &backup) != 0 && !strcmp(lut.look_names[3], "New"));
    backup.order[0] ^= 1;
    fail_write = true;
    assert(zvp_photo_manage(&lut, PHOTO_LOCK, NULL, 0) != 0 && !zvp_photo_locked(&lut, 3));
    fail_write = false;
    /* Exercise restore and rollback with hardware off. */
    lut.active_sel = 0;
    fail_write = true;
    assert(zvp_photo_restore(&lut, &backup) == -EIO);
    assert(!strcmp(lut.look_names[3], "New") && !zvp_photo_locked(&lut, 3));
    fail_write = false;
    assert(!zvp_photo_restore(&lut, &backup) && !lut.active_sel);
    assert(!load_photo_bundle(&lut) && zvp_photo_locked(&lut, 3));
    assert(!strcmp(lut.look_names[3], "Night-1") && lut.favorite[3]);
    assert(normal.crc32 == before);
    backup.order[0] = backup.order[1];
    backup.crc = zvp_lut_crc32(&backup, offsetof(zvp_photo_file_t, crc));
    assert(photo_unpack(&lut, &backup) != 0 && lut.photo_order[0] == 3);
    fail_write = true;
    assert(zvp_lut_select_slot(&lut, 0, true, false) == -EIO);
    assert(lut.last_cfg_rc == -EIO && lut.cfg_dirty);
    fail_write = false;
    assert(!zvp_lut_flush_pending_cfg(&lut) && !lut.cfg_dirty && !lut.last_cfg_rc);
    test_backup();
    puts("Eight presets: pin, lock, backup round-trip, invalid order and write failure passed");
    puts("Photo P01-P08: defaults, hints, invalid CRC, isolated edits and favorites passed");
    return 0;
}
