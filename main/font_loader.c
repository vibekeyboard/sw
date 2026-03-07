#include "font_loader.h"

#include "esp_log.h"
#include "esp_partition.h"
#include "lvgl.h"

#include <string.h>
#include <stdlib.h>

static const char *TAG = "font_loader";

#define VKFN_MAGIC   "VKFN"
#define VKFN_VERSION 1
#define MAX_FONTS    4

/* ── Binary format structs (packed, read via memcpy for safe access) ── */

typedef struct __attribute__((packed)) {
    char     magic[4];
    uint16_t version;
    uint16_t font_count;
    uint8_t  reserved[8];
} vkfn_file_header_t;   /* 16 bytes */

typedef struct __attribute__((packed)) {
    uint32_t bitmap_offset;
    uint32_t bitmap_size;
    uint32_t glyph_dsc_offset;
    uint32_t glyph_count;
    uint16_t cmap_count;
    uint8_t  bpp;
    uint8_t  bitmap_format;
    uint16_t line_height;
    int16_t  base_line;
    int16_t  underline_position;
    uint16_t underline_thickness;
    uint8_t  reserved[4];
} vkfn_font_entry_t;    /* 32 bytes */

typedef struct __attribute__((packed)) {
    uint32_t range_start;
    uint16_t range_length;
    uint16_t glyph_id_start;
    uint16_t list_length;
    uint8_t  type;
    uint8_t  reserved;
    uint32_t unicode_list_offset;
    uint32_t glyph_id_ofs_list_offset;
} vkfn_cmap_entry_t;    /* 20 bytes */

/* ── Runtime state ── */

static const uint8_t          *s_map_base;
static lv_font_fmt_txt_dsc_t   s_font_dsc[MAX_FONTS];
static lv_font_t               s_fonts[MAX_FONTS];
static lv_font_fmt_txt_cmap_t *s_cmaps[MAX_FONTS];   /* malloc'd per font */
static int                     s_font_count;

esp_err_t font_loader_init(void)
{
    /* Find the "fonts" data partition (type=data, subtype=0x40) */
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, 0x40, "fonts");
    if (!part) {
        ESP_LOGE(TAG, "Partition 'fonts' not found");
        return ESP_ERR_NOT_FOUND;
    }

    /* mmap the entire partition (read-only, through flash cache) */
    esp_partition_mmap_handle_t mmap_handle;
    esp_err_t err = esp_partition_mmap(part, 0, part->size,
                                       ESP_PARTITION_MMAP_DATA,
                                       (const void **)&s_map_base,
                                       &mmap_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mmap failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Mapped fonts partition at %p (%lu KB)",
             s_map_base, (unsigned long)(part->size / 1024));

    /* ── Parse file header ── */
    vkfn_file_header_t hdr;
    memcpy(&hdr, s_map_base, sizeof(hdr));

    if (memcmp(hdr.magic, VKFN_MAGIC, 4) != 0) {
        ESP_LOGE(TAG, "Bad magic (expected VKFN)");
        return ESP_ERR_INVALID_ARG;
    }
    if (hdr.version != VKFN_VERSION) {
        ESP_LOGE(TAG, "Unsupported version %u (expected %u)",
                 hdr.version, VKFN_VERSION);
        return ESP_ERR_INVALID_VERSION;
    }
    if (hdr.font_count == 0 || hdr.font_count > MAX_FONTS) {
        ESP_LOGE(TAG, "Invalid font count %u", hdr.font_count);
        return ESP_ERR_INVALID_ARG;
    }
    s_font_count = hdr.font_count;

    /* ── Parse each font ── */
    const uint8_t *ptr = s_map_base + sizeof(vkfn_file_header_t);

    for (int i = 0; i < s_font_count; i++) {
        /* Read font entry header (memcpy avoids unaligned access) */
        vkfn_font_entry_t entry;
        memcpy(&entry, ptr, sizeof(entry));
        ptr += sizeof(entry);

        uint16_t cmap_count = entry.cmap_count;

        /* Allocate cmap array (~20 bytes × cmap_count on heap) */
        s_cmaps[i] = calloc(cmap_count, sizeof(lv_font_fmt_txt_cmap_t));
        if (!s_cmaps[i]) {
            ESP_LOGE(TAG, "cmap alloc failed for font %d", i);
            return ESP_ERR_NO_MEM;
        }

        /* Parse each cmap entry */
        for (int j = 0; j < cmap_count; j++) {
            vkfn_cmap_entry_t ce;
            memcpy(&ce, ptr, sizeof(ce));
            ptr += sizeof(ce);

            s_cmaps[i][j].range_start    = ce.range_start;
            s_cmaps[i][j].range_length   = ce.range_length;
            s_cmaps[i][j].glyph_id_start = ce.glyph_id_start;
            s_cmaps[i][j].list_length    = ce.list_length;
            s_cmaps[i][j].type           = (lv_font_fmt_txt_cmap_type_t)ce.type;
            s_cmaps[i][j].unicode_list   =
                ce.unicode_list_offset
                    ? (const uint16_t *)(s_map_base + ce.unicode_list_offset)
                    : NULL;
            s_cmaps[i][j].glyph_id_ofs_list =
                ce.glyph_id_ofs_list_offset
                    ? (const void *)(s_map_base + ce.glyph_id_ofs_list_offset)
                    : NULL;
        }

        /* Build lv_font_fmt_txt_dsc_t (zero-copy pointers into mmap) */
        memset(&s_font_dsc[i], 0, sizeof(lv_font_fmt_txt_dsc_t));
        s_font_dsc[i].glyph_bitmap =
            s_map_base + entry.bitmap_offset;
        s_font_dsc[i].glyph_dsc =
            (const lv_font_fmt_txt_glyph_dsc_t *)(s_map_base + entry.glyph_dsc_offset);
        s_font_dsc[i].cmaps         = s_cmaps[i];
        s_font_dsc[i].cmap_num      = cmap_count;
        s_font_dsc[i].bpp           = entry.bpp;
        s_font_dsc[i].bitmap_format = entry.bitmap_format;

        /* Build lv_font_t */
        memset(&s_fonts[i], 0, sizeof(lv_font_t));
        s_fonts[i].get_glyph_dsc    = lv_font_get_glyph_dsc_fmt_txt;
        s_fonts[i].get_glyph_bitmap = lv_font_get_bitmap_fmt_txt;
        s_fonts[i].line_height      = entry.line_height;
        s_fonts[i].base_line        = entry.base_line;
        s_fonts[i].subpx            = LV_FONT_SUBPX_NONE;
        s_fonts[i].underline_position  = (int8_t)entry.underline_position;
        s_fonts[i].underline_thickness = (int8_t)entry.underline_thickness;
        s_fonts[i].dsc              = &s_font_dsc[i];

        ESP_LOGI(TAG, "Font %d: %dpx %dbpp, %lu glyphs, %u cmaps, bitmap %luB",
                 i, entry.line_height, entry.bpp,
                 (unsigned long)entry.glyph_count, cmap_count,
                 (unsigned long)entry.bitmap_size);
    }

    ESP_LOGI(TAG, "Loaded %d font(s) from flash partition", s_font_count);
    return ESP_OK;
}

const lv_font_t *font_loader_get(int idx)
{
    if (idx < 0 || idx >= s_font_count) {
        return NULL;
    }
    return &s_fonts[idx];
}
