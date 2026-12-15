/*
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* build as C and as C++:  cc -I include scripts/tests/prefbar_wire_selftest.c   /  c++ -x c++ ... */
#include "prefbar/telemetry_wire.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static prefbar_wire_t good(void)
{
    prefbar_wire_t p;
    memset(&p, 0, sizeof p);
    p.magic = PREFBAR_WIRE_MAGIC; p.version = PREFBAR_WIRE_VERSION; p.size = sizeof p;
    p.sequence = 1; p.corner = PREFBAR_CORNER_TL; p.rows = 3;
    p.background_enabled = 1; p.background_opacity = 70; p.font_size = 24;
    p.margin_x = 20; p.margin_y = 20; p.r = p.g = p.b = p.a = 1.0f;
    strcpy(p.text[0], "FPS 60.0");
    return p;
}

int main(void)
{
    prefbar_wire_t p;
    CHECK(sizeof(prefbar_wire_t) == 1489);
    CHECK(offsetof(prefbar_wire_t, text) == 49);
    p = good(); { unsigned char b[4]; memcpy(b, &p.magic, 4); CHECK(!memcmp(b, "PBAR", 4)); }
    p = good(); CHECK(prefbar_wire_valid(&p, sizeof p) == 1);
    CHECK(offsetof(prefbar_wire_t, text) == 49);
    CHECK(prefbar_wire_valid(NULL, sizeof p) == 0);
    p = good(); CHECK(prefbar_wire_valid(&p, sizeof p - 1) == 0);      /* length mismatch */
    p = good(); p.magic ^= 1;          CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.version = 2;         CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.size = 10;           CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.sequence = 0;        CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.rows = 0;            CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.rows = PREFBAR_ROWS + 1; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.flags = PREFBAR_WIRE_FLAG_TEXT_SHADOW | PREFBAR_WIRE_FLAG_TOUCHPAD_TOGGLE | PREFBAR_WIRE_FLAG_OVERLAY_ENABLED | PREFBAR_WIRE_FLAG_HORIZONTAL; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL | PREFBAR_WIRE_FLAG_HORIZONTAL_GAP_SHORT; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL; CHECK(prefbar_wire_valid(&p, sizeof p)); /* medium */
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL | PREFBAR_WIRE_FLAG_HORIZONTAL_GAP_LONG; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL; CHECK(prefbar_wire_valid(&p, sizeof p)); /* centered default */
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL | PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_LEFT; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL | PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_RIGHT; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_LEFT; CHECK(!prefbar_wire_valid(&p, sizeof p)); /* alignment only in horizontal mode */
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL | PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_MASK; CHECK(!prefbar_wire_valid(&p, sizeof p)); /* reserved alignment */
    p = good(); p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL_GAP_MASK; CHECK(!prefbar_wire_valid(&p, sizeof p)); /* reserved 11 */
    p = good(); p.flags = 0x80; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.rows = PREFBAR_ROWS;    CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.corner = PREFBAR_CORNER_TR; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.corner = PREFBAR_CORNER_BL; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.corner = PREFBAR_CORNER_BR; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.corner = PREFBAR_CORNER_BR + 1; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.background_enabled = 2; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.background_opacity = 101; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.background_enabled = 0; p.background_opacity = 0; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.background_opacity = 100; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.font_size = 9;       CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.font_size = 97;      CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.margin_x = NAN;      CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.margin_y = -1.0f;    CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.margin_x = INFINITY; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.r = 1.5f;            CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.a = 0.0f;            CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.a = 0.5f;            CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.a = 1.0f;            CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.a = -0.01f;          CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.a = 1.01f;           CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.a = NAN;             CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.layout = PREFBAR_LAYOUT_GRID; CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.layout = PREFBAR_LAYOUT_PC;   CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.layout = PREFBAR_LAYOUT_MAX + 1; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.spacing = PREFBAR_SPACING_TIGHT;  CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.spacing = PREFBAR_SPACING_LOOSE;  CHECK(prefbar_wire_valid(&p, sizeof p));
    p = good(); p.spacing = PREFBAR_SPACING_MAX + 1; CHECK(!prefbar_wire_valid(&p, sizeof p));
    p = good(); p.layout = PREFBAR_LAYOUT_PC; p.flags = PREFBAR_WIRE_FLAG_HORIZONTAL;
    CHECK(!prefbar_wire_valid(&p, sizeof p)); /* table layouts are vertical cards */
    p = good(); p.layout = PREFBAR_LAYOUT_GRID; p.flags = PREFBAR_WIRE_FLAG_TEXT_SHADOW;
    CHECK(prefbar_wire_valid(&p, sizeof p));

    /* sanitizer: text layouts blank every control byte, table layouts keep cells */
    {
        char row[32];
        snprintf(row, sizeof row, "A%cB%c%cC", PREFBAR_CELL_SEP, PREFBAR_ST_GOOD, 0x01);
        prefbar_sanitize_row(row, sizeof row, 0);
        CHECK(!strcmp(row, "A B  C"));
        snprintf(row, sizeof row, "A%cB%c%cC", PREFBAR_CELL_SEP, PREFBAR_ST_GOOD, 0x01);
        prefbar_sanitize_row(row, sizeof row, 1);
        CHECK(row[1] == PREFBAR_CELL_SEP && row[3] == PREFBAR_ST_GOOD && row[4] == ' ');
        memset(row, 'x', sizeof row);
        prefbar_sanitize_row(row, sizeof row, 1);
        CHECK(row[sizeof row - 1] == '\0');          /* always terminated */
        row[0] = (char)0xC3; row[1] = '\0';
        prefbar_sanitize_row(row, sizeof row, 1);
        CHECK(row[0] == ' ');                          /* non-ASCII is never kept */
    }

    /* thresholds: monotone, and fps is the one metric where higher is better */
    CHECK(prefbar_level_load(10) == PREFBAR_LEVEL_GOOD && prefbar_level_load(75) == PREFBAR_LEVEL_WARN &&
          prefbar_level_load(95) == PREFBAR_LEVEL_HOT);
    CHECK(prefbar_level_temp(74) == PREFBAR_LEVEL_GOOD && prefbar_level_temp(75) == PREFBAR_LEVEL_WARN &&
          prefbar_level_temp(89) == PREFBAR_LEVEL_WARN && prefbar_level_temp(90) == PREFBAR_LEVEL_HOT);
    CHECK(prefbar_level_ssd_temp(50) == PREFBAR_LEVEL_GOOD && prefbar_level_ssd_temp(60) == PREFBAR_LEVEL_WARN &&
          prefbar_level_ssd_temp(75) == PREFBAR_LEVEL_HOT);
    CHECK(prefbar_level_fps(60) == PREFBAR_LEVEL_GOOD && prefbar_level_fps(40) == PREFBAR_LEVEL_WARN &&
          prefbar_level_fps(20) == PREFBAR_LEVEL_HOT);
    CHECK(prefbar_style_for_level(PREFBAR_LEVEL_HOT, 0) == PREFBAR_ST_HOT &&
          prefbar_style_for_level(PREFBAR_LEVEL_GOOD, 1) == PREFBAR_ST_BIG_GOOD);
    CHECK(prefbar_style_is_big(PREFBAR_ST_BIG_WARN) && !prefbar_style_is_big(PREFBAR_ST_WARN));
    CHECK(prefbar_style_is_label(PREFBAR_ST_CPU) && prefbar_style_is_label(PREFBAR_ST_LABEL) &&
          !prefbar_style_is_label(PREFBAR_ST_VALUE) && !prefbar_style_is_label(PREFBAR_ST_UNIT));
    CHECK(PREFBAR_STYLE_FIRST == 0x11 && PREFBAR_STYLE_LAST == 0x1f);
    CHECK(PREFBAR_WIRE_VERSION == 8u);
    CHECK(PREFBAR_ROWS == 15);
    CHECK(sizeof(prefbar_wire_t) == 1489u);
    printf(fails ? "PrefBar wire selftest: %d FAILED\n" : "PrefBar wire selftest: all passed\n", fails);
    return fails != 0;
}
