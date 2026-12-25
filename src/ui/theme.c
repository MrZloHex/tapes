#include "theme.h"

#include <string.h>

#include "font.h"

/* Colours: generated from docs/design/mockup/v2/skins-reference.py (the studio colours
 * mapped through each style's table; colours a style does not map stay as in the
 * studio style). The last entry is the style's "wave" colour for the input scope. */
static const uint32_t PALETTE[STYLE_COUNT][K_COUNT] = {
    [STYLE_STUDIO] = {
        0x121316, 0x1B1C1F, 0x26272B, 0x303238, 0x0E0F11, 0x3C3F46, 0xE2E3E7, 0x8B8E96,
        0xC3C6CE, 0xB9BCC4, 0xFFAF00, 0x15161A, 0xF2555A, 0xD93D42, 0x6A2327, 0x5A2023,
        0x4CC38A, 0xE8C547, 0xFF7A1A, 0x17181B, 0x1E1F23, 0x2B2D31, 0x1C1D20, 0x000000,
        0x565B66, 0x62656D, 0x4A3A12, 0x33363D, 0x6A2A2C, 0x6CB6FF, 0x4A4D55, 0xAEB4C0,
        0x6F727A, 0x222327, 0xC89A2A, 0xE2E3E7,
    },
    [STYLE_LIGHT] = {
        0xDAD6CE, 0xD6D2CA, 0xF7F6F3, 0xDEDAD2, 0xB5B0A6, 0xE3DFD7, 0x1F1E1B, 0x6E6A62,
        0x3A3833, 0x4A4741, 0xC2410C, 0xFFFFFF, 0xD12F36, 0xD12F36, 0xF3C9CB, 0xD9777B,
        0x17885A, 0xD4A400, 0xA16207, 0xFFFFFF, 0xF1EEE8, 0xE9E6DF, 0xE4E0D8, 0x8E897F,
        0xCFCAC0, 0xA39E94, 0xF6D9C8, 0xE7E3DB, 0xF3C9CB, 0x1D6FD1, 0xBEB9AF, 0x55514A,
        0x9A958B, 0xECE9E3, 0x9A5A1A, 0x55514A,
    },
    [STYLE_DECK] = {    /* the workstation look (docs/design/rx): graphite, one orange */
        0x0B0C0E, 0x111214, 0x1A1B1F, 0x15161A, 0x060708, 0x303237, 0xE6E3DC, 0xA0A3AA,
        0xD4D1CA, 0xA0A3AA, 0xFF6A1F, 0x1A0D05, 0xF2555A, 0x5A2320, 0x6A2327, 0x5A2023,
        0x5CCB86, 0xE8C547, 0xFFC04A, 0x0B0C0E, 0x131417, 0x17181C, 0x222429, 0x000000,
        0x55585F, 0x6A6E76, 0x3F281F, 0x2C2F35, 0x6A2A2C, 0x7FD4FF, 0x3A2F28, 0x9A9DA4,
        0x6A6E76, 0x222429, 0xFF6A1F, 0xD8D3C4,
    },
    [STYLE_CLASSIC] = {
        0x050911, 0x0B121E, 0x111B2B, 0x1D2C44, 0x060A11, 0x2A3A52, 0xDCE6F2, 0x7C8BA1,
        0xBFD0E6, 0xA9B8CC, 0x4FD1FF, 0x04121C, 0xFF5D6C, 0xD93D42, 0x6A2327, 0x5A2023,
        0x3EE08F, 0xE8C547, 0xFFB347, 0x060B14, 0x0C1422, 0x172335, 0x142033, 0x000000,
        0x3C5270, 0x56657B, 0x0E3A4D, 0x1B2A40, 0x6A2A2C, 0xFFD23F, 0x3A4A62, 0x45E07A,
        0x5E6E86, 0x101A2A, 0x2C9CC4, 0x45E07A,
    },
    [STYLE_L400] = {    /* K_FAINT and K_LEDOFF darker than the reference: labels and rulers on the
                         * grey-green read (about 2.4:1 on the wells, as the other styles' faint text) */
        0xB7BDAE, 0xD5CBB6, 0xE9E2D2, 0xE9E2D2, 0x9A917D, 0xD2C8B2, 0x24231F, 0x77705F,
        0x4A463C, 0x4A463C, 0x1F3BB3, 0xF4F0E6, 0xC8281E, 0xC8281E, 0xE3B5AE, 0xD98A82,
        0x1E7F6E, 0xB8860B, 0xB8610A, 0xC6CBBB, 0xD0D4C6, 0xDDD4C0, 0xD6CDB9, 0x6F6857,
        0xA9AE9E, 0x857E6C, 0xAEB7D6, 0xB7BCAC, 0xE3B5AE, 0xC2410C, 0x8E8572, 0x3A3D35,
        0x8F8877, 0xB8BDAD, 0x77705F, 0x3A3D35,
    },
};
static const uint32_t CASSETTE[STYLE_COUNT][C_COUNT] = {
    [STYLE_STUDIO] = {
        0x3B3B41, 0x232327, 0x5A5A62, 0x1B1B1E, 0x17110B, 0x2B2B30, 0x4A4A52, 0x0E0E10,
        0x8E8E96, 0x3A3A40, 0x0B0B0D, 0xFFAF00, 0xC9463D, 0xECE6D4, 0xB9B2A0, 0x70707A,
        0x151517, 0x33333A, 0xE4E4E8, 0x6E6E76, 0x000000, 0xFFFFFF, 0xC9A46A, 0x2A1C12,
        0x44301F, 0x6B4C33, 0xFFE9C8, 0x7A5638, 0xE9C9A4, 0xF6F4EE, 0xBDB9AE, 0x8E8B82,
        0xA9A69C, 0xDAD7CE, 0x8C8C94, 0xD6D6DA, 0x7C7C84,
    },
    [STYLE_LIGHT] = {
        0xF6F4EF, 0xE6E2DA, 0x8E897F, 0xA39E94, 0xBEB9AF, 0xE3DFD7, 0xA39E94, 0xCFCAC0,
        0x8E897F, 0x77736A, 0x2E2C28, 0xC2410C, 0xC2410C, 0xFFFFFF, 0xCFCAC0, 0x8E897F,
        0x4A4741, 0x8E897F, 0xF4F2ED, 0xA39E94, 0x5A554C, 0xFFFFFF, 0xC9A46A, 0x2A1C12,
        0x44301F, 0x6B4C33, 0xFFE9C8, 0x7A5638, 0xE9C9A4, 0xF6F4EE, 0xBDB9AE, 0x8E8B82,
        0xA9A69C, 0xDAD7CE, 0x8C8C94, 0xD6D6DA, 0x7C7C84,
    },
    [STYLE_DECK] = {
        0x343536, 0x161617, 0x5A5A62, 0x1B1B1E, 0x17110B, 0x2B2B30, 0x4A4A52, 0x0E0E10,
        0x8E8E96, 0x3A3A40, 0x0B0B0D, 0xFF6A1F, 0xFF6A1F, 0xE8E3D5, 0xB9B2A0, 0x70707A,
        0x151517, 0x33333A, 0xE4E4E8, 0x6E6E76, 0x000000, 0xFFFFFF, 0xC9A46A, 0x2A1C12,
        0x44301F, 0x6B4C33, 0xFFE9C8, 0x7A5638, 0xE9C9A4, 0xF6F4EE, 0xBDB9AE, 0x8E8B82,
        0xA9A69C, 0xDAD7CE, 0x8C8C94, 0xD6D6DA, 0x7C7C84,
    },
    [STYLE_CLASSIC] = {
        0x0A1524, 0x07101C, 0x45E07A, 0x0A1524, 0x0E2A1A, 0x0A1524, 0x2C9C58, 0x050911,
        0x2C9C58, 0x2C9C58, 0x050911, 0xFFD23F, 0x2C9C58, 0xECE6D4, 0x2C9C58, 0x45E07A,
        0x07101C, 0x2C9C58, 0x45E07A, 0x1B6A3C, 0x000000, 0x45E07A, 0x45E07A, 0x0C3320,
        0x17603A, 0x45E07A, 0xB8FFD0, 0x45E07A, 0xFFD23F, 0x10233B, 0x0A1524, 0x4FD1FF,
        0x2A6F8F, 0x4FD1FF, 0x1B6A3C, 0x45E07A, 0x1B6A3C,
    },
    [STYLE_L400] = {
        0xE6E1D3, 0xCFC8B6, 0x8E8572, 0x8E8572, 0xA9A08C, 0xD2C8B2, 0x9A917D, 0x3A3835,
        0x77705F, 0x6F6857, 0x2A2927, 0x1F3BB3, 0x1F3BB3, 0xFBF9F3, 0xC9C2B0, 0x6F6857,
        0x3A3835, 0x8E8572, 0xF2EEE4, 0x9A917D, 0x3C3220, 0xFFFFFF, 0xC9A46A, 0x2A1C12,
        0x44301F, 0x6B4C33, 0xFFE9C8, 0x7A5638, 0xE9C9A4, 0xF6F4EE, 0xBDB9AE, 0x8E8B82,
        0xA9A69C, 0xDAD7CE, 0x8C8C94, 0xD6D6DA, 0x7C7C84,
    },
};

#define NO_SHADOW { 0, 0, 0, 0 }

static const ui_theme THEMES[STYLE_COUNT] = {
    [STYLE_STUDIO] = {
        .id = STYLE_STUDIO, .key = "studio", .name = "Dark studio",
        .k = PALETTE[STYLE_STUDIO], .cass = CASSETTE[STYLE_STUDIO],
        .sans = FACE_INTER, .semi = FACE_INTER_SEMI, .mono = FACE_JBMONO, .base_px = 12,
        .app_top = 0x1B1C1F, .app_bot = 0x1B1C1F,
        .tb_top = 0x2B2D31, .tb_bot = 0x2B2D31, .tb_edge = 0x0E0F11, .tb_text = 0xE2E3E7, .tb_dim = 0x8B8E96,
        .tb_mark = 0xFFAF00,
        .sb_top = 0x2B2D31, .sb_bot = 0x2B2D31,
        .pn_top = 0x26272B, .pn_bot = 0x26272B, .r_panel = 4, .pn_shadow = NO_SHADOW,
        .strip = STRIP_FILL, .strip_a = 0x303238, .strip_b = 0x303238, .strip_text = 0xC3C6CE,
        .strip_px = 10, .strip_ls = 0.08f, .strip_semi = 1, .lb_ls = 0.07f, .lb_semi = 1,
        .r_key = 4, .key_shadow = NO_SHADOW,
        .sg_pad = 1, .r_sg = 4, .r_sgb = 3, .led_round = 0,
        .r_field = 4, .r_lane = 3, .r_hb = 3, .well_inset = NO_SHADOW,
        .lcd = 0, .menu_bg = 0x303238, .menu_shadow = { 8, 24, 0.55f, 0x000000 },
        .meter = { METER_STUDIO, 0x121316, 0x0E0F11, 0x4CC38A, 0xE8C547, 0xF2555A, 0, 0xE2E3E7, 0x6F727A },
        .knob = KNOB_STUDIO, .hatch = 0xFFFFFF, .hatch_a = 0.03f, .cass_shadow = 0.55f,
        .swatch = { 0x1B1C1F, 0x26272B, 0xFFAF00 },
    },
    [STYLE_LIGHT] = {
        .id = STYLE_LIGHT, .key = "light", .name = "Light desk",
        .k = PALETTE[STYLE_LIGHT], .cass = CASSETTE[STYLE_LIGHT],
        .sans = FACE_DMSANS, .semi = FACE_DMSANS_SEMI, .mono = FACE_DMMONO, .base_px = 12,
        .app_top = 0xD6D2CA, .app_bot = 0xD6D2CA,
        .tb_top = 0xE9E6DF, .tb_bot = 0xE9E6DF, .tb_edge = 0xB5B0A6, .tb_text = 0x1F1E1B, .tb_dim = 0x6E6A62,
        .tb_mark = 0xC2410C,
        .sb_top = 0xE9E6DF, .sb_bot = 0xE9E6DF,
        .pn_top = 0xF7F6F3, .pn_bot = 0xF7F6F3, .r_panel = 4, .pn_shadow = { 1, 2, 0.10f, 0x3C321E },
        .strip = STRIP_FILL, .strip_a = 0xDEDAD2, .strip_b = 0xDEDAD2, .strip_text = 0x3A3833,
        .strip_px = 10, .strip_ls = 0.08f, .strip_semi = 1, .lb_ls = 0.07f, .lb_semi = 1,
        .r_key = 4, .key_shadow = NO_SHADOW,
        .sg_pad = 1, .r_sg = 4, .r_sgb = 3, .led_round = 0,
        .r_field = 4, .r_lane = 3, .r_hb = 3, .well_inset = NO_SHADOW,
        .lcd = 0, .menu_bg = 0xDEDAD2, .menu_shadow = { 8, 24, 0.28f, 0x3C321E },
        .meter = { METER_PRINT, 0xFFFFFF, 0xB5B0A6, 0x3A3833, 0x3A3833, 0xD12F36, 0, 0x3A3833, 0x8E897F },
        .knob = KNOB_LIGHT, .hatch = 0x000000, .hatch_a = 0.05f, .cass_shadow = 0.55f,
        .swatch = { 0xD6D2CA, 0xF7F6F3, 0xC2410C },
    },
    [STYLE_DECK] = {
        .id = STYLE_DECK, .key = "deck", .name = "Tape deck",
        .k = PALETTE[STYLE_DECK], .cass = CASSETTE[STYLE_DECK],
        .sans = FACE_BARLOW, .semi = FACE_BARLOW_SEMI, .mono = FACE_JBMONO, .base_px = 12,
        .app_top = 0x111214, .app_bot = 0x111214,
        .tb_top = 0x202227, .tb_bot = 0x1A1B1F, .tb_edge = 0x060708, .tb_text = 0xE6E3DC, .tb_dim = 0xA0A3AA,
        .tb_mark = 0xFF6A1F,
        .sb_top = 0x18191D, .sb_bot = 0x18191D,
        .pn_top = 0x1A1B1F, .pn_bot = 0x1A1B1F, .r_panel = 3, .pn_shadow = NO_SHADOW,
        .strip = STRIP_FILL, .strip_a = 0x15161A, .strip_b = 0x15161A, .strip_text = 0xD4D1CA,
        .strip_px = 11, .strip_ls = 0.10f, .strip_semi = 1, .lb_ls = 0.06f, .lb_semi = 1,
        .r_key = 3, .key_ls = 0.05f, .key_upper = 1,
        .bev_hi = 0.06f, .key_shadow = NO_SHADOW,
        .sg_pad = 2, .r_sg = 3, .r_sgb = 2, .sg_ls = 0.05f, .sg_upper = 1,
        .led_round = 1,
        .r_field = 3, .r_lane = 2, .r_hb = 3, .well_inset = NO_SHADOW,
        .lcd = 1, .lcd_bg = 0xA5B096, .lcd_edge = 0x000000, .lcd_text = 0x18210F, .lcd_inset = 0.35f,
        .menu_bg = 0x1D1F23, .menu_shadow = { 8, 24, 0.55f, 0x000000 },
        .meter = { METER_VFD, 0x0B0C0E, 0x060708, 0xFF7A1F, 0xFFC04A, 0xFF3B30, 0x2B1E15, 0xFFE2C8, 0 },
        .knob = KNOB_DECK, .hatch = 0xFFFFFF, .hatch_a = 0.03f, .cass_shadow = 0.55f,
        .swatch = { 0x111214, 0x1A1B1F, 0xFF6A1F },
        .lcd_face = FACE_SHARETECH, .key_px = 11.5f, .key_grad = 0.08f, .strip_edge = 0x2A2C32,
        .meta_sans = 1, .meta_px = 11.5f,
        .sg_lit = 1, .sg_on_top = 0x45484F, .sg_on_bot = 0x393C42, .sg_on_text = 0xFFFFFF,
        .led_glow = 1, .row_sel = 0x262A31, .lb_px = 10.5f,
    },
    [STYLE_CLASSIC] = {
        .id = STYLE_CLASSIC, .key = "classic", .name = "Classic editor",
        .k = PALETTE[STYLE_CLASSIC], .cass = CASSETTE[STYLE_CLASSIC],
        .sans = FACE_PLEX, .semi = FACE_PLEX_SEMI, .mono = FACE_PLEXMONO, .base_px = 12,
        .app_top = 0x0B121E, .app_bot = 0x0B121E,
        .tb_top = 0x172335, .tb_bot = 0x172335, .tb_edge = 0x060A11, .tb_text = 0xDCE6F2, .tb_dim = 0x7C8BA1,
        .tb_mark = 0x4FD1FF,
        .sb_top = 0x172335, .sb_bot = 0x172335,
        .pn_top = 0x111B2B, .pn_bot = 0x111B2B, .r_panel = 2, .pn_shadow = NO_SHADOW,
        .strip = STRIP_GRADIENT, .strip_a = 0x22355A, .strip_b = 0x16243A, .strip_text = 0xBFD0E6,
        .strip_px = 10, .strip_ls = 0.06f, .strip_semi = 1, .lb_ls = 0.07f, .lb_semi = 1,
        .r_key = 2, .bev_hi = 0.10f, .key_shadow = NO_SHADOW,
        .sg_pad = 1, .r_sg = 2, .r_sgb = 2, .led_round = 0,
        .r_field = 2, .r_lane = 2, .r_hb = 2, .well_inset = NO_SHADOW,
        .lcd = 0, .menu_bg = 0x1D2C44, .menu_shadow = { 8, 24, 0.55f, 0x000000 },
        .meter = { METER_SMOOTH, 0x050911, 0x060A11, 0x3EE08F, 0xE8C547, 0xFF5D6C, 0, 0xDCE6F2, 0 },
        .knob = KNOB_CLASSIC, .hatch = 0x78AAFF, .hatch_a = 0.05f, .cass_outline_label = 1, .cass_shadow = 0,
        .swatch = { 0x0B121E, 0x111B2B, 0x4FD1FF },
    },
    [STYLE_L400] = {
        .id = STYLE_L400, .key = "l400", .name = "Pearlcorder L400",
        .k = PALETTE[STYLE_L400], .cass = CASSETTE[STYLE_L400],
        .sans = FACE_JOST, .semi = FACE_JOST_SEMI, .mono = FACE_SHARETECH, .base_px = 13,
        .app_top = 0xE0D7C4, .app_bot = 0xCFC5AF,
        .tb_top = 0x3B3A38, .tb_bot = 0x252423, .tb_edge = 0x141413, .tb_text = 0xEDE7DA, .tb_dim = 0xB5AE9E,
        .tb_mark = 0xEDE7DA, .tb_dark = 1,
        .sb_clear = 1,
        .pn_top = 0xEEE8DA, .pn_bot = 0xE3DBC8, .r_panel = 8, .pn_hi = 0.8f, .pn_shadow = { 1, 2, 0.18f, 0x3C2D14 },
        .strip = STRIP_CLEAR, .strip_a = 0xE9E2D2, .strip_b = 0xE9E2D2, .strip_text = 0x5A5548,
        .strip_px = 10, .strip_ls = 0.16f, .strip_semi = 0, .lb_ls = 0.12f, .lb_semi = 0,
        .r_key = 5, .bev_hi = 0.75f, .bev_lo = 0.25f, .bev_lo_w = 1, .bev_lo_rgb = 0x5A461E,
        .key_shadow = { 1, 2, 0.35f, 0x3C2D14 },
        .sg_pad = 1, .r_sg = 5, .r_sgb = 4, .led_round = 0,
        .r_field = 4, .r_lane = 3, .r_hb = 3, .well_inset = { 1, 3, 0.35f, 0x1E2314 },
        .lcd = 1, .lcd_bg = 0xB4BAA9, .lcd_edge = 0x2A2927, .lcd_text = 0x23261F, .lcd_inset = 0.35f,
        .menu_bg = 0xF1ECDF, .menu_shadow = { 8, 24, 0.35f, 0x3C2D14 },
        .meter = { METER_LCD, 0xB4BAA9, 0x2A2927, 0x2A2D25, 0x2A2D25, 0x2A2D25, 0xA5AC98, 0, 0 },
        .knob = KNOB_L400, .hatch = 0x000000, .hatch_a = 0.06f, .cass_shadow = 0.55f,
        .swatch = { 0xD5CBB6, 0xE9E2D2, 0x1F3BB3 },
    },
};

const ui_theme *theme_get(int id)
{
    if (id < 0 || id >= STYLE_COUNT) id = STYLE_DEFAULT;
    return &THEMES[id];
}

int theme_find(const char *key)
{
    if (key)
        for (int i = 0; i < STYLE_COUNT; i++)
            if (!strcmp(THEMES[i].key, key)) return i;
    return -1;
}
