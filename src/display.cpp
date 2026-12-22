#include "display.h"
#include "app_registry.h"
#include "attaky_logo.h"
#include "cardkb2.h"
#include "idf/idf_wifi.h"
#include "idf/launcher_platform.h"
#include "mykeyboard.h"
#include "onlineLauncher.h"
#include "powerSave.h"
#include "ram_profile.h"
#include "sd_functions.h"
#include "settings.h"
#include "utils.h"
#include <cstring>
#include <globals.h>
#include <vector>

// The panel, its data bus and every pin come from the TFT_* / USE_* build flags
// in boards/<board>/platformio.ini — DisplayDrivers builds the whole chain from
// them. See the library's README for the flag vocabulary.
tft_display *tft = new tft_display();

/***************************************************************************************
** Function name: displayScrollingText
** Description:   Scroll large texts into screen
***************************************************************************************/
void displayScrollingText(const String &text, Opt_Coord &coord) {
    int len = text.length();
    static String displayText = "";
    static int i = 0;
    static long _lastmillis = 0;
#if defined(E_PAPER_DISPLAY)
    const int deadTime = 2000;
#else
    const int deadTime = 200;
#endif
    if (!displayText.startsWith(text)) i = 0;
    displayText = text + "        "; // Add spaces for smooth looping
    int scrollLen = len + 8;         // Full text plus space buffer
    tft->setTextColor(coord.fgcolor, coord.bgcolor);
    if (len < coord.size) {
        // Text fits within limit, no scrolling needed
        return;
    } else if (launcherMillis() > _lastmillis + deadTime) {
        String scrollingPart =
            displayText.substring(i, i + (coord.size - 1)); // Display charLimit characters at a time
        tft->fillRect(
            coord.x, coord.y, (coord.size - 1) * LW * tft->getTextSize(), LH * tft->getTextSize(), BGCOLOR
        ); // Clear display area
        tft->setCursor(coord.x, coord.y);
        tft->setCursor(coord.x, coord.y);
        tft->print(scrollingPart);
        if (i >= scrollLen - coord.size) i = -1; // Loop back
        _lastmillis = launcherMillis();
#if defined(E_PAPER_DISPLAY)
        if (i == -1) {
            i = 0;
        } else i = i + 5;
#else
        i++;
        if (i == 1) _lastmillis = launcherMillis() + 1000;
#endif

        tft->display(false);
    }
}

/***************************************************************************************
** Function name: drawCharAt
** Description:   one character in explicit colours, current text colours kept
***************************************************************************************/
void drawCharAt(int32_t x, int32_t y, char c, uint16_t fg, uint16_t bg) {
    const uint16_t oldFg = tft->getTextColor();
    const uint16_t oldBg = tft->getTextBgColor();
    tft->setTextColor(fg, bg);
    tft->drawString(String(c), x, y);
    tft->setTextColor(oldFg, oldBg);
}

/***************************************************************************************
** Function name: drawOutlinedText
** Description:   Draw outlined text using a transparent sprite
***************************************************************************************/
#if defined(USE_EPD_PAINTER) || defined(USE_GXEPD2)
static void drawOutlinedText(
    const String &text, int32_t x, int32_t y, uint16_t textColor, uint16_t outlineColor, uint8_t outline
) {
    // The DisplayDrivers software sprite these e-paper backends use
    // (lib/DisplayDrivers/src/backends/swsprite.cpp) has no real font
    // renderer -- its drawString() is a stub that never plots glyph pixels,
    // so the sprite-based outline trick below (used on every other backend)
    // silently draws nothing here. Draw straight onto the real display
    // instead: nothing reaches the physical panel until the caller's own
    // tft->display() call, so offset copies here are free of flicker.
    if (outline == 0) {
        tft->setTextColor(textColor);
        tft->drawString(text, x, y, 1);
        return;
    }

    const int8_t radius = static_cast<int8_t>(outline);
    tft->setTextColor(outlineColor);
    for (int8_t dx = -radius; dx <= radius; ++dx) {
        for (int8_t dy = -radius; dy <= radius; ++dy) {
            if (dx == 0 && dy == 0) continue;
            tft->drawString(text, x + dx, y + dy, 1);
        }
    }
    tft->setTextColor(textColor);
    tft->drawString(text, x, y, 1);
}
#else
static void drawOutlinedText(
    const String &text, int32_t x, int32_t y, uint16_t textColor, uint16_t outlineColor, uint8_t outline
) {
    if (outline == 0) {
        tft->setTextColor(textColor);
        tft->drawString(text, x, y, 1);
        return;
    }

    const uint8_t textSize = tft->getTextSize();
    const int16_t textW = tft->textWidth(text, 1);
    const int16_t textH = tft->fontHeight(1);
    const int16_t spriteW = textW + 2 * outline;
    const int16_t spriteH = textH + 2 * outline;

    static tft_sprite sprite(tft);
    static int16_t cachedW = 0;
    static int16_t cachedH = 0;

    if (cachedW != spriteW || cachedH != spriteH) {
        sprite.deleteSprite();

        if (!sprite.createSprite(spriteW, spriteH)) {
            cachedW = 0;
            cachedH = 0;

            tft->setTextColor(textColor);
            tft->drawString(text, x, y, 1);
            return;
        }

        cachedW = spriteW;
        cachedH = spriteH;
    }

    uint16_t transparentColor = 0;
    while (transparentColor == textColor || transparentColor == outlineColor) { ++transparentColor; }

    sprite.fillScreen(transparentColor);
    sprite.setTextSize(textSize);
    sprite.setTextColor(outlineColor);

    const int8_t radius = static_cast<int8_t>(outline);

    for (int8_t dx = -radius; dx <= radius; ++dx) {
        for (int8_t dy = -radius; dy <= radius; ++dy) {
            if (dx == 0 && dy == 0) continue;

            sprite.drawString(text, outline + dx, outline + dy, 1);
        }
    }

    sprite.setTextColor(textColor);
    sprite.drawString(text, outline, outline, 1);

    sprite.pushSprite(x - outline, y - outline, transparentColor);
}
#endif

static inline void drawOptionsErase(const Opt_Coord &coord) {
    if (coord.boxW == 0 || coord.boxH == 0) return;
    tft->fillRect(coord.boxX, coord.boxY, coord.boxW, coord.boxH, coord.bgcolor);
    tft->display(false);
}

/***************************************************************************************
** Function name: resetTftDisplay
** Description:   set cursor to 0,0, screen and text to default color
***************************************************************************************/
void resetTftDisplay(int x, int y, uint16_t fc, int size, uint16_t bg, uint16_t screen) {
    tft->setCursor(x, y);
    tft->fillScreen(screen);
    tft->setTextSize(size);
    tft->setTextColor(fc, bg);
}

/***************************************************************************************
** Function name: setTftDisplay
** Description:   set cursor, font color, size and bg font color
***************************************************************************************/
void setTftDisplay(int x, int y, uint16_t fc, int size, uint16_t bg) {
    if (x >= 0 && y < 0) tft->setCursor(x, tft->getCursorY());      // if -1 on x, sets only y
    else if (x < 0 && y >= 0) tft->setCursor(tft->getCursorX(), y); // if -1 on y, sets only x
    else if (x >= 0 && y >= 0) tft->setCursor(x, y);                // if x and y > 0, sets both
    tft->setTextSize(size);
    tft->setTextColor(fc, bg);
}

/***************************************************************************************
** Function name: TouchFooter
** Description:   Draw touch screen footer
***************************************************************************************/
void TouchFooter(uint16_t color) {
#if defined(HAS_TOUCH) && !defined(HAS_TOUCH_NO_BORDER)
    tft->drawRoundRect(5 + RES, tftHeight + 2, tftWidth - 10 - 2 * RES, (_fm * LH + 4), 5, color);
    tft->setTextColor(color);
    tft->setTextSize(_fm);
    tft->drawString("<<<", 11 + RES, tftHeight + 4);
    tft->drawCentreString("SEL", tftWidth / 2, tftHeight + 4, 1);
    tft->drawRightString(">>>", tftWidth - (RES + 11), tftHeight + 4, 1);
#endif
}

/***************************************************************************************
** Function name: TouchFooter
** Description:   Draw touch screen footer
***************************************************************************************/
void TouchFooter2(uint16_t color) {
#if defined(HAS_TOUCH) && !defined(HAS_TOUCH_NO_BORDER)
    tft->drawRoundRect(5 + RES, tftHeight + 2, tftWidth - 10 - 2 * RES, (_fm * LH + 4), 5, color);
    tft->setTextColor(color);
    tft->setTextSize(_fm);
    tft->drawString("<<", 11 + RES, tftHeight + 4);
    tft->drawCentreString("LAUNCHER", tftWidth / 2, tftHeight + 4, 1);
    tft->drawRightString(">>", tftWidth - (RES + 11), tftHeight + 4, 1);
#endif
}

/***************************************************************************************
** Function name: brandInkTouchesCell
** Description:   True when the wordmark's XBM ink intersects the sprinkle
**                character cell at (cx, cy). Only those cells are blanked in
**                the sprinkle, so digits keep falling everywhere else — around
**                the letters, in the inter-letter gaps and inside counters —
**                and the logo reads as embedded in the digit field instead of
**                sitting on an empty rectangular band.
***************************************************************************************/
static bool brandInkTouchesCell(int cx, int cy, int cellW, int cellH, int logoX, int logoY) {
    int x0 = cx - logoX; // cell rect in logo-local coordinates
    int y0 = cy - logoY;
    int x1 = x0 + cellW;
    int y1 = y0 + cellH;
    if (x1 <= 0 || y1 <= 0 || x0 >= ATTAKY_LOGO_W || y0 >= ATTAKY_LOGO_H) return false;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > ATTAKY_LOGO_W) x1 = ATTAKY_LOGO_W;
    if (y1 > ATTAKY_LOGO_H) y1 = ATTAKY_LOGO_H;
    const int bytesPerRow = (ATTAKY_LOGO_W + 7) / 8;
    for (int py = y0; py < y1; py++) {
        const uint8_t *row = ATTAKY_LOGO_BITMAP + py * bytesPerRow;
        for (int px = x0; px < x1; px++) {
            if (row[px >> 3] & (1 << (px & 7))) return true;
        }
    }
    return false;
}

/***************************************************************************************
** Function name: drawMatrixRainFrame
** Description:   One frame of the Matrix Rain boot animation (CFG "Matrix Rain").
**                Columns of hex glyphs fall at individual speeds; every frame the
**                cell behind the head is redrawn dimmer with a fresh glyph (the
**                classic shimmer), the bright head advances and the tail cell is
**                erased. Cells the wordmark's ink touches (same test as the static
**                sprinkle, brandInkTouchesCell) and cells under the title are
**                never written: the rain falls around the strokes, through the
**                counters and gaps, and the brand block is never struck — so it
**                never needs healing and cannot flicker on this canvasless panel.
**                Self-throttled (~22 fps) because the boot gate calls
**                initDisplay() much more often than that. Returns true on ticks
**                that drew.
***************************************************************************************/
#if !defined(HEADLESS) && !defined(E_PAPER_DISPLAY)
static bool
drawMatrixRainFrame(int topMargin, int logoX, int logoY, int titleX, int titleY, int titleW, int titleH) {
    static int cols = 0, rows = 0, cachedTop = -1, cachedLogoX = -2, cachedLogoY = -2;
    static std::vector<int16_t> headY, speed, trail;
    static std::vector<uint8_t> blocked; // cols * rows, 1 = never write this cell
    static uint32_t lastFrame = 0;

    const int cw = LW * _fp;
    const int ch = LH * _fp;
    if (cw < 4 || ch < 4) return true;
    const int newCols = tftWidth / cw;
    const int newRows = (tftHeight - topMargin) / ch;
    if (newCols < 1 || newRows < 4) return true;

    if (newCols != cols || newRows != rows || topMargin != cachedTop || logoX != cachedLogoX ||
        logoY != cachedLogoY) {
        cols = newCols;
        rows = newRows;
        cachedTop = topMargin;
        cachedLogoX = logoX;
        cachedLogoY = logoY;
        headY.assign(cols, 0);
        speed.assign(cols, 1);
        trail.assign(cols, 8);
        blocked.assign((size_t)cols * rows, 0);
        if (logoX >= 0) {
            for (int c = 0; c < cols; c++) {
                for (int r = 0; r < rows; r++) {
                    const int px = c * cw, py = topMargin + r * ch;
                    const bool inTitle =
                        px + cw > titleX && px < titleX + titleW && py + ch > titleY && py < titleY + titleH;
                    if (inTitle || brandInkTouchesCell(px, py, cw, ch, logoX, logoY))
                        blocked[(size_t)r * cols + c] = 1;
                }
            }
        }
        for (int c = 0; c < cols; c++) {
            headY[c] = -(int16_t)launcherRandom(0, rows); // staggered spawn (one fall cycle)
            speed[c] = 1 + (int16_t)launcherRandom(0, 3);
            trail[c] = (int16_t)launcherRandom(rows * 3 / 10, rows * 6 / 10);
        }
    }
    auto isBlocked = [&](int c, int y) { return blocked[(size_t)y * cols + c] != 0; };

    uint32_t now = launcherMillis();
    if (now - lastFrame < 45) return false; // throttled: the field is unchanged
    lastFrame = now;

    static constexpr const char *glyphs = "0123456789ABCDEF";
    tft->setTextSize(_fp);
    for (int c = 0; c < cols; c++) {
        for (int s = 0; s < speed[c]; s++) {
            int16_t y = headY[c];
            if (y >= 0 && !isBlocked(c, y)) {
                // redraw the previous head dimmer with a fresh glyph (the
                // classic shimmer, one cell deep to keep the churn gentle)
                tft->setTextColor(DARKGREY, BGCOLOR);
                tft->setCursor(c * cw, topMargin + y * ch);
                tft->print(glyphs[launcherRandom(0, 16)]);
            }
            // erase the tail cell that just fell out of the trail
            int16_t ty = y - trail[c];
            if (ty >= 0 && !isBlocked(c, ty)) tft->fillRect(c * cw, topMargin + ty * ch, cw, ch, BGCOLOR);
            y++;
            if (y >= rows) {
                // the column ran out: wipe what is left of its trail and respawn
                for (int16_t wy = y - trail[c] > 0 ? y - trail[c] : 0; wy < rows; wy++)
                    if (!isBlocked(c, wy)) tft->fillRect(c * cw, topMargin + wy * ch, cw, ch, BGCOLOR);
                y = -(int16_t)launcherRandom(0, rows * 55 / 100 + 1);
                speed[c] = 1 + (int16_t)launcherRandom(0, 3);
                trail[c] = (int16_t)launcherRandom(rows * 3 / 10, rows * 6 / 10);
            }
            headY[c] = y;
            if (y >= 0 && !isBlocked(c, y)) {
                tft->setTextColor(FGCOLOR, BGCOLOR);
                tft->setCursor(c * cw, topMargin + y * ch);
                tft->print(glyphs[launcherRandom(0, 16)]);
            }
        }
    }
    return true;
}
#endif // !HEADLESS && !E_PAPER_DISPLAY

/***************************************************************************************
** Function name: drawRocketFrame
** Description:   One frame of the Rocket boot animation (CFG "Boot Animation").
**                A cartoon rocket (white body, red nose and fins, round blue window)
**                shoots from the bottom-left corner of the splash to the top-right
**                corner, drawn pointing right in a 22x13 grid and rotated 45 degrees.
**                It has a flickering yellow/orange jet from the tail and leaves
**                fading sparks behind. After it leaves the screen it waits a moment
**                and launches again. Like the rain, nothing is drawn or erased on
**                the wordmark's ink cells or under the title, so the brand block
**                stays clean (the rocket passes behind it). Self-throttled (~30 fps)
**                because the boot gate calls initDisplay() much more often than that.
**                Returns true on ticks that drew.
***************************************************************************************/
#if !defined(HEADLESS) && !defined(E_PAPER_DISPLAY)
static bool
drawRocketFrame(int topMargin, int logoX, int logoY, int titleX, int titleY, int titleW, int titleH) {
    // Cartoon rocket pointing right. '#' = red outline / nose / fins, 'W' = white
    // body, 'o' = window rim, 'b' = blue window glass, '.' = transparent.
    static const char *shape[] = {
        "....#####.............",
        "...#######............",
        "...#################..",
        "..##WWWWWWWWWWWWWW#...",
        "..##WWWWWooWWWWWWWW#..",
        "..##WWWWobboWWWWWWWW#.",
        "..##WWWWobboWWWWWWWWW#",
        "..##WWWWobboWWWWWWWWW#",
        "..##WWWWobboWWWWWWWW#.",
        "..##WWWWWooWWWWWWW#...",
        "...#################..",
        "...#######............",
        "....#####.............",
    };
    static constexpr int kSrcW = 22;
    static constexpr int kSrcH = 13;
    static constexpr int kBox = 29;  // side of the rotated sprite box
    static constexpr int kTailX = 8; // tail anchor inside the rotated box
    static constexpr int kTailY = 20;

    struct Run {
        int8_t dx, dy, len;
        uint8_t type; // 0 = outline / nose / fins (FGCOLOR), 1 = body (white), 2 = window (sky blue)
    };
    struct Rect {
        int16_t x, y, w, h;
    };
    struct Spark {
        float x, y;
        int8_t life;
    };

    // Rotate the sprite once: the rocket points up-right, about 45 degrees.
    static std::vector<Run> runs;
    static bool runsBuilt = false;
    if (!runsBuilt) {
        runsBuilt = true;
        const float c45 = 0.70710678f;
        const float cu = (kSrcW - 1) / 2.0f, cv = (kSrcH - 1) / 2.0f;
        const float half = (kBox - 1) / 2.0f;
        for (int dy = 0; dy < kBox; dy++) {
            int runStart = -1, runLen = 0, runType = -1;
            auto flush = [&]() {
                if (runLen > 0)
                    runs.push_back({(int8_t)runStart, (int8_t)dy, (int8_t)runLen, (uint8_t)runType});
                runStart = -1;
                runLen = 0;
                runType = -1;
            };
            for (int dx = 0; dx < kBox; dx++) {
                const float xp = dx - half, yp = dy - half;
                // inverse of the 45 degree rotation: back to the unrotated sprite grid
                const float u = cu + c45 * (xp - yp);
                const float v = cv + c45 * (xp + yp);
                const int iu = (int)(u + 0.5f), iv = (int)(v + 0.5f);
                int type = -1;
                if (iu >= 0 && iu < kSrcW && iv >= 0 && iv < kSrcH) {
                    const char ch = shape[iv][iu];
                    if (ch == '#' || ch == 'o') type = 0;
                    else if (ch == 'W') type = 1;
                    else if (ch == 'b') type = 2;
                }
                if (type == runType && type >= 0) {
                    runLen++;
                } else {
                    flush();
                    if (type >= 0) {
                        runStart = dx;
                        runLen = 1;
                        runType = type;
                    }
                }
            }
            flush();
        }
    }

    static std::vector<Rect> prev; // rects drawn on the last frame (wiped first)
    static std::vector<Spark> sparks;
    static float rx = 0, ry = 0;                // top-left of the rotated sprite box
    static float dirX = 0.707f, dirY = -0.707f; // flight direction (up-right)
    static float speed = 0;                     // current speed, px per frame
    static int phase = 0;                       // 0 = hidden, 1 = on screen igniting, 2 = blasting off
    static int phaseFrames = 0;
    static uint32_t lastFrame = 0;
    static int cachedW = -1, cachedH = -1, cachedTop = -2, cachedLogoX = -3, cachedLogoY = -3;
    static bool cachedFits = false;

    if (tftWidth < kBox + 16 || tftHeight < kBox + 16) return true;

    if (tftWidth != cachedW || tftHeight != cachedH || topMargin != cachedTop || logoX != cachedLogoX ||
        logoY != cachedLogoY || (logoX >= 0) != cachedFits) {
        cachedW = tftWidth;
        cachedH = tftHeight;
        cachedTop = topMargin;
        cachedLogoX = logoX;
        cachedLogoY = logoY;
        cachedFits = logoX >= 0;
        prev.clear();
        sparks.clear();
        phase = 0;
        phaseFrames = launcherRandom(2, 10); // first rocket appears within about a third of a second
    }

    uint32_t now = launcherMillis();
    if (now - lastFrame < 33) return false; // throttled: the field is unchanged
    lastFrame = now;

    // A rect is free when it lies on the panel and misses the title and the wordmark ink.
    auto isFree = [&](int x, int y, int w, int h) {
        if (x >= tftWidth || y >= tftHeight || x + w <= 0 || y + h <= 0) return false;
        if (logoX >= 0) {
            if (x < titleX + titleW && x + w > titleX && y < titleY + titleH && y + h > titleY) return false;
            if (brandInkTouchesCell(x, y, w, h, logoX, logoY)) return false;
        }
        return true;
    };

    // 1. Wipe what the last frame drew.
    bool drew = false;
    for (const Rect &r : prev) {
        if (isFree(r.x, r.y, r.w, r.h)) {
            tft->fillRect(r.x, r.y, r.w, r.h, BGCOLOR);
            drew = true;
        }
    }
    prev.clear();

    // 2. State machine: wait hidden -> sit on screen at the bottom-left and ignite ->
    //    blast off fast to the top-right corner.
    if (phase == 0) {
        if (--phaseFrames <= 0) {
            phase = 1;
            rx = (float)launcherRandom(4, 18);
            ry = (float)(tftHeight - kBox - 2 - launcherRandom(0, 16));
            phaseFrames = launcherRandom(8, 15); // about 0.25 .. 0.5 s of ignition on screen
            sparks.clear();
        } else {
            return drew;
        }
    }
    if (phase == 1) {
        if (--phaseFrames <= 0) {
            phase = 2;
            const float dx = ((float)tftWidth + 2.0f) - rx;
            const float dy = -(float)kBox - 2.0f - ry;
            const float len = sqrtf(dx * dx + dy * dy);
            dirX = dx / len;
            dirY = dy / len;
            speed = 1.5f; // starts slow, then the blast-off accelerates
        }
    } else if (phase == 2) {
        speed += 1.1f;
        if (speed > 11.0f) speed = 11.0f;
        rx += dirX * speed;
        ry += dirY * speed;
        if (rx > (float)tftWidth + 2.0f || ry < -(float)kBox - 2.0f) {
            phase = 0;
            phaseFrames = launcherRandom(10, 30); // 0.33 .. 1 s before the next rocket
        }
    }

    if (phase != 0) {
        const int ix = (int)rx, iy = (int)ry;
        auto put = [&](int x, int y, int w, int h, uint16_t c) {
            if (!isFree(x, y, w, h)) return;
            tft->fillRect(x, y, w, h, c);
            prev.push_back({(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h});
        };
        // cartoon jet from the tail, pointing down-left and wobbling each frame
        const int tx = ix + kTailX, ty = iy + kTailY;
        if (phase == 1) {
            // ignition: a small flame licking the tail
            put(tx - 2, ty + 1, 2, 2, (uint16_t)0xFFE0);
            if (launcherRandom(0, 2) == 0) put(tx - 4, ty + 3, 1, 1, (uint16_t)0xFD20);
        } else {
            const int fl = 2 + launcherRandom(0, 2) + (int)(speed / 3.0f);
            put(tx - 3, ty + 1, 3, 3, (uint16_t)0xFFE0); // bright yellow core
            put(tx - 5, ty + 3, 3, 3, (uint16_t)0xFD20); // orange
            if (fl >= 4) put(tx - 8, ty + 6, 2, 2, (uint16_t)0xFD20);
            if (fl >= 5) put(tx - 10, ty + 8, 2, 2, (uint16_t)0xF800); // red tip
            if (fl >= 6) put(tx - 12, ty + 10, 1, 1, (uint16_t)0xF800);
        }
        // the rotated cartoon rocket: horizontal runs per row
        for (const Run &r : runs) {
            const uint16_t c = r.type == 0 ? FGCOLOR : (r.type == 1 ? (uint16_t)0xFFFF : (uint16_t)0x5D9F);
            put(ix + r.dx, iy + r.dy, r.len, 1, c);
        }
        // sparks while flying: new ones at the tail, then drift down-left and age
        if (phase == 2) {
            const int n = launcherRandom(1, 3);
            for (int i = 0; i < n; i++)
                sparks.push_back(
                    {rx + (float)(kTailX - 1),
                     ry + (float)(kTailY + 1) + (float)launcherRandom(0, 3) - 1.0f,
                     (int8_t)launcherRandom(8, 14)}
                );
        }
        for (size_t i = 0; i < sparks.size();) {
            Spark &sp = sparks[i];
            sp.x -= 1.0f + (float)launcherRandom(0, 9) / 10.0f;
            sp.y += 1.0f + (float)launcherRandom(0, 9) / 10.0f;
            sp.life--;
            if (sp.life <= 0 || sp.x < 0 || sp.y > (float)(tftHeight - 1)) {
                sparks[i] = sparks.back();
                sparks.pop_back();
                continue;
            }
            const uint16_t c = sp.life > 8 ? (uint16_t)0xFD20 : (sp.life > 4 ? ALCOLOR : DARKGREY);
            put((int)sp.x, (int)sp.y, sp.life > 5 ? 2 : 1, 1, c);
            i++;
        }
    }
    return true;
}
#endif // !HEADLESS && !E_PAPER_DISPLAY

/***************************************************************************************
** Function name: bootBrandHit
** Description:   True when (x, y) falls on the boot splash brand block (the
**                wordmark plus the "Launcher" title), using the same geometry
**                initDisplay() paints it with. Panels too small for the block
**                fall back to the stock centre ninth of the screen.
***************************************************************************************/
bool bootBrandHit(int x, int y) {
    const int blockH = ATTAKY_LOGO_H + 6 + LH * 3;
    const int logoY = (tftHeight - blockH) / 2;
    const bool fits = tftWidth >= (ATTAKY_LOGO_W + 16) && tftHeight >= blockH + 40 && logoY > 10;
    if (!fits) {
        const int tx = tftWidth / 3, ty = tftHeight / 3;
        return x > tx && x < tx * 2 && y > ty && y < ty * 2;
    }
    const int logoX = (tftWidth - ATTAKY_LOGO_W) / 2;
    return x >= logoX && x < logoX + ATTAKY_LOGO_W && y >= logoY && y < logoY + blockH;
}

/***************************************************************************************
** Function name: BootScreen
** Description:   Start Display functions and display bootscreen
***************************************************************************************/
void initDisplay(bool doAll) {
#ifndef HEADLESS
    String txt;
    int cor, _x, _y, show;

#ifdef E_PAPER_DISPLAY // epaper display draws only once
    static bool runOnce = false;
    if (runOnce && !doAll) {
        vTaskDelay(50 / portTICK_PERIOD_MS);
        return;
    }
    runOnce = true;

#endif

    tft->drawRoundRect(3, 3, tftWidth - 6, tftHeight - 6, 5, FGCOLOR);

    int matrixTopMargin = 10;
#if defined(HAS_TOUCH) || defined(HAS_KEYBOARD) || defined(USE_CARDKB2)
    std::vector<MenuOptions> &bootAppShortcuts = launcherBootAppShortcuts();
    if (!bootAppShortcuts.empty()) matrixTopMargin = drawBootAppShortcuts(bootAppShortcuts) + 2;
#endif

    // Brand block geometry, computed once and shared with the painter below.
    const int brandTitleH = LH * 3;
    const int brandBlockH = ATTAKY_LOGO_H + 6 + brandTitleH;
    const int brandLogoY = (tftHeight - brandBlockH) / 2;
    const bool brandFits =
        tftWidth >= (ATTAKY_LOGO_W + 16) && tftHeight >= brandBlockH + 40 && brandLogoY > matrixTopMargin;
    // The sprinkle blanks only the cells the wordmark's ink actually touches
    // (see brandInkTouchesCell): every other cell keeps receiving digits, so
    // the logo sits embedded in the digit field. The ink cells are written as
    // opaque spaces (an idempotent no-op on an already-BGCOLOR panel) and the
    // painter below re-stamps the ink on top each pass — nothing is ever
    // cleared and redrawn (no canvas -> a clear-and-redraw cycle would read
    // as flicker; an untouched cell needs none).
    const int brandLogoX = (tftWidth - ATTAKY_LOGO_W) / 2;
    const String brandTitle = "Launcher";
    const int brandTitleY = brandLogoY + ATTAKY_LOGO_H + 6;

    // The brand block is stamped every pass of the static sprinkle, but with
    // the rain only on ticks that drew (between ticks nothing touches it).
    bool brandStamp = true;
    // Title cell rect: neither the rain nor the sprinkle writes under it (the
    // opaque title stamp would otherwise overpaint a fresh digit every pass).
    tft->setTextSize(3);
    const int titleW = tft->textWidth(brandTitle, 1);
    const int titleX = (tftWidth - titleW) / 2;
#if !defined(E_PAPER_DISPLAY)
    if (matrixRain || rocketAnim) {
        bool drew = false;
        if (matrixRain)
            drew = drawMatrixRainFrame(
                matrixTopMargin,
                brandFits ? brandLogoX : -1,
                brandLogoY,
                titleX,
                brandTitleY,
                titleW,
                brandTitleH
            );
        if (rocketAnim)
            drew = drawRocketFrame(
                       matrixTopMargin,
                       brandFits ? brandLogoX : -1,
                       brandLogoY,
                       titleX,
                       brandTitleY,
                       titleW,
                       brandTitleH
                   ) ||
                   drew;
        brandStamp = drew;
    } else
#endif // !E_PAPER_DISPLAY
    // Static random-character sprinkle (stock upstream splash); only the
    // wordmark's ink cells are held clean, everything else keeps falling.
    {
        tft->setTextSize(_fp);
        tft->setCursor(10, matrixTopMargin);
        cor = 0;
        show = launcherRandom(0, 40);
        _x = tft->getCursorX();
        _y = tft->getCursorY();

#if defined(E_PAPER_DISPLAY)
        // On e-paper, printing one character at a time (doAll fills every cell) is far more
        // draw calls than the panel needs — the per-character odd/even colour is not worth it
        // here anyway, so accumulate each row and push it as a single string.
        bool batchRow = doAll;
        String rowBuffer;
        int rowBufferY = _y;
#endif

        while (tft->getCursorY() < (tftHeight - (LH + 4))) {
            cor = launcherRandom(0, 11);
            tft->setTextSize(_fp);
            show = launcherRandom(0, 40);
            if (show == 0 || doAll) {
                if (cor == 10) {
                    txt = " ";
                } else if (cor & 1) {
                    tft->setTextColor(odd_color, BGCOLOR);
                    txt = String(cor);
                } else {
                    tft->setTextColor(even_color, BGCOLOR);
                    txt = String(cor);
                }

                if (_x >= (tftWidth - (LW * _fp + 4))) {
#if defined(E_PAPER_DISPLAY)
                    if (batchRow && rowBuffer.length() > 0) {
                        tft->setTextColor(FGCOLOR, BGCOLOR);
                        tft->drawString(rowBuffer, 10, rowBufferY);
                        rowBuffer = "";
                    }
#endif
                    _x = 10;
                    _y += LH * _fp;
#if defined(E_PAPER_DISPLAY)
                    rowBufferY = _y;
#endif
                } else if (_x < 10) {
                    _x = 10;
                }
                if (_y >= (tftHeight - (LH * _fp + LH * _fp / 2))) break;
                // Never write a cell the wordmark's ink touches or the title
                // covers: an opaque glyph (even a space) there wipes the
                // letter pixels until the next stamp, which reads as drops
                // hitting the logo. The e-paper row buffer still gets a space
                // to keep its columns aligned (it is drawn before the stamp).
                const bool brandCell =
                    brandFits && ((_x + LW * _fp > titleX && _x < titleX + titleW &&
                                   _y + LH * _fp > brandTitleY && _y < brandTitleY + brandTitleH) ||
                                  brandInkTouchesCell(_x, _y, LW * _fp, LH * _fp, brandLogoX, brandLogoY));
                tft->setCursor(_x, _y);
#if defined(E_PAPER_DISPLAY)
                if (batchRow) rowBuffer += brandCell ? String(" ") : txt;
                else
#endif
                    if (!brandCell)
                    tft->print(txt);
                _x += LW * _fp;
            } else {
                _x += LW * _fp;

                if (_x >= (tftWidth - (LW * _fp + 4))) {
                    _x = 10;
                    _y += LH * _fp;
                    ALIVIATE_TASK;
                }
            }
            tft->setCursor(_x, _y);
        }
#if defined(E_PAPER_DISPLAY)
        if (batchRow && rowBuffer.length() > 0) {
            tft->setTextColor(FGCOLOR, BGCOLOR);
            tft->drawString(rowBuffer, 10, rowBufferY);
        }
#endif
    } // end of the !matrixRain sprinkle block
    tft->setTextSize(_fg);

    // Attaky brand block: the wordmark in the UI colour stacked above the
    // "Launcher" title, both centered on the panel as one unit. Panels too
    // small for the block fall back to the plain outlined title.
    {
        const String &title = brandTitle;
        if (brandFits) {
            // Neither the sprinkle nor the rain ever writes an ink cell or a
            // title cell, so the block is stamped over a settled field and
            // stays put: drawXBitmap writes only the letter pixels and the
            // title cells carry their own opaque background — nothing to
            // clear, nothing to flicker. The idempotent re-stamp is invisible
            // and self-healing; with the rain it runs only on ticks that drew.
            if (brandStamp) {
                tft->drawXBitmap(
                    brandLogoX, brandLogoY, ATTAKY_LOGO_BITMAP, ATTAKY_LOGO_W, ATTAKY_LOGO_H, FGCOLOR
                );
                tft->setTextSize(3);
                tft->setTextColor(FGCOLOR, BGCOLOR);
                tft->drawCentreString(title, tftWidth / 2, brandTitleY, 1);
            }
        } else {
            const int32_t titleX = (tftWidth - tft->textWidth(title, 1)) / 2;
            drawOutlinedText(title, titleX, tftHeight / 2 - 10, FGCOLOR, BGCOLOR, 3);
        }
    }

    tft->setTextSize(_fg);
    tft->setTextColor(FGCOLOR);

    String selectedAppName = launcherSelectedBootAppName();
    if (!selectedAppName.isEmpty()) {
        selectedAppName = selectedAppName.substring(0, tftWidth / (_fm * LW) - 4);
        tft->setTextSize(_fm);
        tft->setTextColor(FGCOLOR, BGCOLOR);
        int appTextY = tftHeight - (1.5 * (_fm * LH) + 10);
        tft->drawCentreString(" " + selectedAppName + " ", tftWidth / 2, appTextY, 1);
    }

    if (doAll) TouchFooter2();
    tft->display(false);
    vTaskDelay(50 / portTICK_PERIOD_MS);
#endif
}
/***************************************************************************************
** Function name: initDisplayLoop
** Description:   Start Display functions and display bootscreen
***************************************************************************************/
void initDisplayLoop() {
    tft->fillScreen(BGCOLOR);
    initDisplay(true);
    vTaskDelay(pdTICKS_TO_MS(250));
    while (!check(AnyKeyPress)) {
        initDisplay();
        vTaskDelay(pdTICKS_TO_MS(50));
    }
    returnToMenu = true;
}

/***************************************************************************************
** Function name: displayCurrentVersion
** Description:   Display Version on Screen before instalation
***************************************************************************************/
void displayCurrentVersion(
    const String &name, const String &author, const String &version, const String &published_at,
    int versionIndex, JsonArray versions
) {
    // tft->fillScreen(BGCOLOR);
    tft->fillRect(0, tftHeight - 5, tftWidth, 5, BGCOLOR);
    tft->drawRoundRect(5, 5, tftWidth - 10, tftHeight - 10, 5, FGCOLOR);
    tft->fillRoundRect(6, 6, tftWidth - 12, tftHeight - 12, 5, BGCOLOR);

    setTftDisplay(10, 10, ~BGCOLOR, _fm, BGCOLOR);
    String name2 = String(name);
    tftprintln(name2, 10, 2);
    // Tall panels have room to put the author on its own line.
    if (panelHeight() > 200) setTftDisplay(10, 50, ALCOLOR, _fm);
    tft->print("by: ");
    tft->setTextColor(~BGCOLOR);
    tft->println(String(author).substring(0, 14));

    tft->setTextColor(ALCOLOR);
    tft->setCursor(10, tft->getCursorY());
    tft->print("v: ");
    tft->setTextColor(~BGCOLOR);
    tft->println(String(version).substring(0, 15));

    tft->setTextColor(ALCOLOR);
    tft->setCursor(10, tft->getCursorY());
    tft->print("from: ");
    tft->setTextColor(~BGCOLOR);
    tft->println(String(published_at));

    if (versions.size() > 1) {
        tft->setTextColor(ALCOLOR);
        drawCharAt(10, tftHeight - (10 + _fm * 9), '<', FGCOLOR, BGCOLOR);
        drawCharAt(tftWidth - (10 + _fm * 6), tftHeight - (10 + _fm * 9), '>', FGCOLOR, BGCOLOR);
        tft->setTextColor(~BGCOLOR);
    }

    setTftDisplay(-1, -1, ALCOLOR, _fm, BGCOLOR);
    tft->drawCentreString("Options", tftWidth / 2, tftHeight - (10 + _fm * 9), 1);
    tft->drawRoundRect(
        tftWidth / 2 - 3 * _fm * 11, tftHeight - (12 + _fm * 9), _fm * 6 * 11, _fm * 8 + 3, 3, ALCOLOR
    );

    int div = versions.size();
    if (div == 0) div = 1;

    TouchFooter(ALCOLOR);

    int bar = int(tftWidth / div);
    if (bar < 5) bar = 5;
    tft->fillRect((tftWidth * versionIndex) / div, tftHeight - 5, bar, 5, ALCOLOR);

    tft->display(false);
}

/***************************************************************************************
** Function name: displayRedStripe
** Description:   Display Red Stripe with information
***************************************************************************************/
void displayRedStripe(const String &text, uint16_t fgcolor, uint16_t bgcolor, bool keepAwake) {
    // save tft settings before showing the stripe
    int _size = tft->getTextSize();
    int _x = tft->getCursorX();
    int _y = tft->getCursorY();
    uint16_t _color = tft->getTextColor();
    uint16_t _bgcolor = tft->getTextBgColor();
    Serial.println(String("Display Red Stripe: ") + text);
    // A stripe is put up to be read, so it restarts the idle clock. Long stages —
    // an HTTP connect, an erase, a retry backoff — otherwise pass without a single
    // wake, and the user ends up watching an unlit screen for the whole of one.
    if (keepAwake) wakeUpScreen();

#if E_PAPER_DISPLAY
    bgcolor = BLACK;
    fgcolor = WHITE;
#endif
#if defined(E_PAPER_DISPLAY) && defined(USE_M5GFX)
    M5.Display.setEpdMode(epd_mode_t::epd_fast);
#endif

    // stripe drawing
    int size = text.length() * LW * _fm < (tft->width() - 2 * _fm * LW) ? _fm : _fp;
    int paddingX = 8;
    int paddingY = 5;
    int rectX = 10;
    int rectW = tftWidth - 20;
    int maxLineChars = (rectW - 2 * paddingX) / (LW * size);
    if (maxLineChars < 1) maxLineChars = 1;

    std::vector<String> lines;
    String line;
    String word;
    auto appendWord = [&]() {
        if (word.isEmpty()) return;

        while (static_cast<int>(word.length()) > maxLineChars) {
            if (!line.isEmpty()) {
                lines.push_back(line);
                line = "";
            }
            lines.push_back(word.substring(0, maxLineChars));
            word = word.substring(maxLineChars);
        }

        int extraSpace = line.isEmpty() ? 0 : 1;
        if (!line.isEmpty() && static_cast<int>(line.length() + extraSpace + word.length()) > maxLineChars) {
            lines.push_back(line);
            line = "";
        }
        if (!line.isEmpty()) line += " ";
        line += word;
        word = "";
    };

    for (size_t i = 0; i < text.length(); ++i) {
        char c = text[i];
        if (c == '\n') {
            appendWord();
            lines.push_back(line);
            line = "";
        } else if (c == ' ') {
            appendWord();
        } else {
            word += c;
        }
    }
    appendWord();
    if (!line.isEmpty() || lines.empty()) lines.push_back(line);

    int lineHeight = size * LH;
    int rectH = static_cast<int>(lines.size()) * lineHeight + 2 * paddingY;
    int maxRectH = tftHeight > 20 ? tftHeight - 20 : tftHeight;
    if (rectH > maxRectH) rectH = maxRectH;
    int rectY = tftHeight / 2 - rectH / 2;
    if (rectY < 0) rectY = 0;

    tft->fillRoundRect(rectX, rectY, rectW, rectH, 7, bgcolor);
    tft->setTextColor(fgcolor, bgcolor);
    tft->setTextSize(size);

    int visibleLines = (rectH - 2 * paddingY) / lineHeight;
    int textY = rectY + (rectH - visibleLines * lineHeight) / 2;
    for (int i = 0; i < visibleLines && i < static_cast<int>(lines.size()); ++i) {
        tft->drawCentreString(lines[i], tftWidth / 2, textY + i * lineHeight, 1);
    }

    tft->display(false);
#if E_PAPER_DISPLAY
#if defined(USE_M5GFX)
    M5.Display.setEpdMode(epd_mode_t::epd_fast);
#endif
#endif
    // return previous tft settings
    tft->setTextSize(_size);
    tft->setTextColor(_color, _bgcolor);
    tft->setCursor(_x, _y);
    vTaskDelay(pdMS_TO_TICKS(10));
}

/***************************************************************************************
** Function name: displayError
** Description:   Show an error via the red stripe, then either wait for a keypress
**               or block for a fixed delay, depending on waitKeyPress.
***************************************************************************************/
void displayError(String txt, bool waitKeyPress) {
    displayRedStripe(txt);
    Serial.println("ERR: " + txt);
    if (!waitKeyPress) {
        const uint32_t tmp = launcherMillis() + 2000;
        while (launcherMillis() < tmp) {
            vTaskDelay(pdMS_TO_TICKS(10));
            if (check(AnyKeyPress)) break;
        }
    }
    while (waitKeyPress && !check(AnyKeyPress)) vTaskDelay(pdMS_TO_TICKS(10));
}

void displayMsg(String txt, bool waitKeyPress) { displayError(txt, waitKeyPress); }

/***************************************************************************************
** Function name: progressHandler
** Description:   Função para manipular o progresso da atualização
** Dependencia: prog_handler =>>    0 - Flash, 1 - SPIFFS
***************************************************************************************/
void progressHandler(size_t progress, size_t total) {
    vTaskDelay(pdMS_TO_TICKS(2));
#if defined(E_PAPER_DISPLAY)
    static unsigned long lastUpdate = 0;
#endif
    static unsigned long lastProgressDraw = 0;
    static size_t lastProgressBarWidth = 0;
    double fraction = (double)progress / (double)total;
    double barWidthFloat = (tftWidth - 40) * fraction;
    size_t barWidth = static_cast<size_t>(barWidthFloat);
    // Serial.printf("Total: %d, Progress: %d, Progress bar width: %d \n", total, progress, barWidth);
    if (progress == 0) {
        lastProgressDraw = launcherMillis();
        lastProgressBarWidth = 0;
        tft->drawPixel(0, 0, 0);
        tft->setTextSize(_fm);
        tft->setTextColor(ALCOLOR);
        tft->fillRoundRect(6, 6, tftWidth - 12, tftHeight - 12, 5, BGCOLOR);
        tft->drawCentreString("-=Launcher=-", tftWidth / 2, panelHeight() > 200 ? 20 : 10, 1);
        tft->drawRoundRect(5, 5, tftWidth - 10, tftHeight - 10, 5, FGCOLOR);
        if (prog_handler == 1) {
            tft->drawRect(18, tftHeight - 28, tftWidth - 36, 17, ALCOLOR);
            tft->fillRect(20, tftHeight - 26, tftWidth - 40, 13, BGCOLOR);
        } else tft->drawRect(18, tftHeight - 47, tftWidth - 36, 17, FGCOLOR);

        String txt;
        switch (prog_handler) {
            case 0: txt = "Installing FW"; break;
            case 1: txt = "Copying Data"; break;
            case 2: txt = "Downloading"; break;
        }
        displayRedStripe(txt);
    }
    if (progress > 0 && progress < total) {
        unsigned long now = launcherMillis();
        if (barWidth == lastProgressBarWidth || now - lastProgressDraw < 80) {
            wakeUpScreen();
            return;
        }
        lastProgressDraw = now;
        lastProgressBarWidth = barWidth;
    }
    tft->drawPixel(0, 0, 0);
    if (prog_handler == 1) tft->fillRect(20, tftHeight - 26, barWidth, 13, ALCOLOR);
    else tft->fillRect(20, tftHeight - 45, barWidth, 13, FGCOLOR);

#if defined(E_PAPER_DISPLAY)
    if (launcherMillis() - lastUpdate > 2000) {
        tft->display();
        lastUpdate = launcherMillis();
    }
#else
    tft->display();
#endif
#if defined(E_PAPER_DISPLAY) && defined(USE_M5GFX)
    M5.Display.setEpdMode(epd_mode_t::epd_fastest);
#endif
    wakeUpScreen();
    vTaskDelay(pdMS_TO_TICKS(2));
}

/***************************************************************************************
** Function name: drawOptions
** Description:   Função para desenhar e mostrar as opçoes de contexto
***************************************************************************************/
Opt_Coord drawOptions(
    int idx, std::vector<Option> &opt, std::vector<MenuOptions> &t_menu, uint16_t fgcolor, uint16_t bgcolor,
    bool border, bool forceFullRedraw, const String &title
) {
    // Cached layout of the previous call, used to tell whether this redraw only moved the
    // selection within the same page (draw just the two changed rows) or whether the page,
    // menu or styling changed (repaint everything). loopOptions is the sole caller and always
    // passes forceFullRedraw=true on the first draw of a session, so stale statics from an
    // unrelated menu can never leak into a partial redraw.
    static int lastIndex = -1;
    static int lastStart = -1;
    static int lastOptionCount = -1;
    static int lastArraySize = -1;
    static bool lastShowPageUp = false;
    static bool lastShowPageDown = false;
    static bool lastBorder = false;
    static uint16_t lastFgcolor = 0;
    static uint16_t lastBgcolor = 0;
    static int lastBoxX = -1;
    static int lastBoxY = -1;
    static String lastTitle;

    int index = idx;
    uint16_t alcolor = ALCOLOR;
#ifdef E_PAPER_DISPLAY
    bgcolor = WHITE; // 0xffff
    alcolor = BLACK; // 0x0000
    fgcolor = BLACK;
#endif

    Opt_Coord coord;
    coord.bgcolor = bgcolor;
    coord.fgcolor = fgcolor;

    t_menu.clear();
    int arraySize = opt.size();
    if (arraySize == 0) { return coord; }

    if (index < 0) index = 0;
    if (index >= arraySize) index = arraySize - 1;

    int lineHeight = _fm * LH;
    const int rowSpacing = 4;
    const int paddingTop = 4;
    const int paddingBottom = 4;
    const int paddingSide = 4;
    int contentWidth = border ? static_cast<int>(tftWidth * 0.8f) : tftWidth - 4;
    if (contentWidth < 1) contentWidth = tftWidth;
    int boxX = border ? (tftWidth - contentWidth) / 2 : 2;

    // Optional question/message inside the box. It wraps on spaces to the box
    // width (at most two lines) instead of being drawn behind the box as a red
    // stripe that the box would hide.
    std::vector<String> titleLines;
    int maxTitleChars = (contentWidth - 2 * paddingSide) / (LW * _fm);
    if (maxTitleChars < 1) maxTitleChars = 1;
    if (title.length() > 0) {
        String line = "";
        int i = 0;
        while (i < static_cast<int>(title.length()) && titleLines.size() < 2) {
            while (i < static_cast<int>(title.length()) && title[i] == ' ') i++;
            int wordStart = i;
            while (i < static_cast<int>(title.length()) && title[i] != ' ') i++;
            String word = title.substring(wordStart, i);
            if (word.length() == 0) continue;
            if (line.length() == 0) {
                while (static_cast<int>(word.length()) > maxTitleChars) {
                    titleLines.push_back(word.substring(0, maxTitleChars));
                    word = word.substring(maxTitleChars);
                }
                line = word;
            } else if (static_cast<int>(line.length() + 1 + word.length()) <= maxTitleChars) {
                line += " ";
                line += word;
            } else {
                titleLines.push_back(line);
                line = word;
            }
        }
        if (line.length() > 0 && titleLines.size() < 2) titleLines.push_back(line);
        if (titleLines.size() == 2 && i < static_cast<int>(title.length()) && titleLines[1].length() >= 2) {
            titleLines[1] = titleLines[1].substring(0, titleLines[1].length() - 2) + "..";
        }
    }
    const bool hasTitle = !titleLines.empty();
    const int titleHeight = hasTitle ? static_cast<int>(titleLines.size()) * lineHeight + rowSpacing : 0;

    int availableHeight = border ? (tftHeight - 20) : (tftHeight - 4);
    availableHeight -= titleHeight;
    int minHeight = lineHeight + paddingTop + paddingBottom;
    if (availableHeight < minHeight) availableHeight = minHeight;

    int totalRows = (availableHeight - paddingTop - paddingBottom + rowSpacing) / (lineHeight + rowSpacing);
    if (totalRows < 1) totalRows = 1;

    int start = 0;
    int optionCount = 0;
    bool showPageUp = false;
    bool showPageDown = false;

#ifdef HAS_TOUCH
    struct PageInfo {
        int start;
        int count;
        bool pageUp;
        bool pageDown;
    };

    std::vector<PageInfo> pages;
    int remaining = arraySize;
    int pageStart = 0;
    while (remaining > 0) {
        bool hasUp = !pages.empty();
        int maxOptions = totalRows - (hasUp ? 1 : 0);
        if (maxOptions < 1) maxOptions = 1;
        int count = remaining < maxOptions ? remaining : maxOptions;
        bool hasDown = (remaining > count);
        if (hasDown) {
            int maxWithDown = totalRows - (hasUp ? 1 : 0) - 1;
            if (maxWithDown < 1) maxWithDown = 1;
            count = count < maxWithDown ? count : maxWithDown;
            if (count >= remaining) hasDown = false;
        }
        if (count < 1) { count = remaining < 1 ? remaining : 1; }

        pages.push_back({pageStart, count, hasUp, hasDown});
        pageStart += count;
        remaining -= count;
    }

    if (pages.empty()) { pages.push_back({0, 0, false, false}); }

    int currentPage = 0;
#ifdef HAS_TOUCH
    int maxRowsAcrossPages = 0;
#endif
    for (size_t p = 0; p < pages.size(); ++p) {
#ifdef HAS_TOUCH
        int rowsForPage = pages[p].count + (pages[p].pageUp ? 1 : 0) + (pages[p].pageDown ? 1 : 0);
        if (rowsForPage > maxRowsAcrossPages) maxRowsAcrossPages = rowsForPage;
#endif

        int pageStartIndex = pages[p].start;
        int pageEndIndex = pageStartIndex + pages[p].count;
        if (pages[p].count == 0 && index == 0) { currentPage = p; }
        if (index >= pageStartIndex && index < pageEndIndex) {
            currentPage = p;
            break;
        }
        if (p == pages.size() - 1) { currentPage = p; }
    }

    start = pages[currentPage].start;
    optionCount = pages[currentPage].count;
    showPageUp = pages[currentPage].pageUp;
    showPageDown = pages[currentPage].pageDown;

    if (optionCount == 0) { optionCount = arraySize < totalRows ? arraySize : totalRows; }
#else
    start = (index / totalRows) * totalRows;
    optionCount = arraySize < totalRows ? arraySize : totalRows;
#endif

    int rowsThisPage = optionCount + (showPageUp ? 1 : 0) + (showPageDown ? 1 : 0);
    if (rowsThisPage < 1) rowsThisPage = 1;

    int rowsForHeight = rowsThisPage;
#ifdef HAS_TOUCH
    rowsForHeight = rowsForHeight > maxRowsAcrossPages ? rowsForHeight : maxRowsAcrossPages;
#else
    rowsForHeight = rowsForHeight > optionCount ? rowsForHeight : optionCount;
#endif
    int contentHeight = paddingTop + paddingBottom + titleHeight + rowsForHeight * lineHeight +
                        (rowsForHeight - 1) * rowSpacing;
    int boxY;
    if (border) {
        boxY = (tftHeight - contentHeight) / 2;
        if (boxY < 10) boxY = 10;
        if (boxY + contentHeight > tftHeight - 10) boxY = tftHeight - 10 - contentHeight;
        if (boxY < 10) boxY = 10;
        if (boxY < 0) boxY = 0;
    } else {
        boxY = 2;
        contentHeight = tftHeight - 4;
    }
    coord.boxX = boxX;
    coord.boxY = boxY;
    coord.boxW = contentWidth;
    coord.boxH = contentHeight;

    // Same page, same menu, same styling, only the selected row moved: repaint just the
    // previously- and newly-selected rows instead of the whole box. Anything structural
    // (paging, menu identity, colors, first draw) falls back to a full repaint.
    bool partialRedraw = !forceFullRedraw && index != lastIndex && start == lastStart &&
                         optionCount == lastOptionCount && arraySize == lastArraySize &&
                         showPageUp == lastShowPageUp && showPageDown == lastShowPageDown &&
                         border == lastBorder && fgcolor == lastFgcolor && bgcolor == lastBgcolor &&
                         boxX == lastBoxX && boxY == lastBoxY && title == lastTitle;
    int prevIndex = lastIndex;

    lastIndex = index;
    lastStart = start;
    lastOptionCount = optionCount;
    lastArraySize = arraySize;
    lastShowPageUp = showPageUp;
    lastShowPageDown = showPageDown;
    lastBorder = border;
    lastFgcolor = fgcolor;
    lastBgcolor = bgcolor;
    lastBoxX = boxX;
    lastBoxY = boxY;
    lastTitle = title;

    bool firstItemSelected = (optionCount > 0 && index == start);
    tft->setTextSize(_fm);

    if (!partialRedraw) {
        if (border) {
            if (firstItemSelected) tft->fillRoundRect(boxX, boxY, contentWidth, contentHeight, 5, bgcolor);
            tft->drawRoundRect(boxX, boxY, contentWidth, contentHeight, 5, fgcolor);
        } else {
            if (firstItemSelected) tft->fillRoundRect(3, 3, tftWidth - 6, tftHeight - 6, 5, bgcolor);
            tft->drawRoundRect(2, 2, tftWidth - 4, tftHeight - 4, 5, fgcolor);
        }
        for (size_t t = 0; t < titleLines.size(); ++t) {
            tft->setTextSize(_fm);
            tft->setTextColor(fgcolor, bgcolor);
            tft->drawCentreString(
                titleLines[t], boxX + contentWidth / 2, boxY + paddingTop + t * lineHeight, 1
            );
        }
    }

    int lineWidth = contentWidth - paddingSide * 2;
    if (lineWidth < 0) lineWidth = contentWidth;
    int charWidth = LW * tft->getTextSize();
    if (charWidth <= 0) charWidth = 1;
    int indicatorWidth = charWidth;
    if (indicatorWidth > lineWidth) indicatorWidth = lineWidth;
    int textStartY = boxY + paddingTop + titleHeight;
    int rowIndex = 0;

    auto addNavLine = [&](const char *text, bool isUp, bool paint) {
        int rowTop = textStartY + rowIndex * (lineHeight + rowSpacing);
        if (paint) {
            int textWidth = strlen(text) * charWidth;
            int navX =
                boxX + paddingSide + 0 > ((lineWidth - textWidth) / 2) ? 0 : ((lineWidth - textWidth) / 2);
            tft->fillRect(boxX + paddingSide, rowTop, lineWidth, lineHeight, bgcolor);
            tft->setCursor(navX, rowTop);
            tft->setTextColor(alcolor, bgcolor);
            tft->drawCentreString(text, tftWidth / 2, rowTop, 1);
        }

        MenuOptions navItem("", isUp ? "-" : "+", nullptr, true, false);
        navItem.setCoords(boxX + paddingSide, rowTop, lineWidth, lineHeight + rowSpacing);
        t_menu.push_back(navItem);

        rowIndex++;
    };
#ifdef HAS_TOUCH
    if (showPageUp) { addNavLine("-- Page Up --", true, !partialRedraw); }
#endif
    for (int i = 0; i < optionCount && (start + i) < arraySize; ++i) {
        ALIVIATE_TASK;
        int optionIndex = start + i;
        int rowTop = textStartY + rowIndex * (lineHeight + rowSpacing);
        int rowLeft = boxX + paddingSide;
        bool rowNeedsPaint = !partialRedraw || optionIndex == index || optionIndex == prevIndex;
        if (rowNeedsPaint && i > 0)
            tft->fillRect(rowLeft, rowTop - rowSpacing, lineWidth, rowSpacing, bgcolor);
        int prefixWidth = 0;
        int cursorX = rowLeft;
#ifdef HAS_TOUCH
        int escWidth = 0;
        bool showEscLabel = (!border && i == 0);
#endif
#ifdef HAS_TOUCH
        if (RES && !border) {
            if (i < (RES / (LH * _fm) + 1)) cursorX += RES - i * LW * _fm;
        }
#endif

        char indicatorChar = (optionIndex == index) ? '>' : ' ';
        if (rowNeedsPaint) {
            tft->setCursor(cursorX, rowTop);
            tft->setTextColor(fgcolor, bgcolor);
            tft->print(indicatorChar);
        }
        prefixWidth += indicatorWidth;
        cursorX += indicatorWidth;

        uint16_t color = opt[optionIndex].color;
        if (color == NO_COLOR) color = fgcolor;
#ifdef E_PAPER_DISPLAY
        color = BLACK;
#endif

        int labelX = cursorX;
        int labelWidth = lineWidth - prefixWidth;
#ifdef HAS_TOUCH
        if (showEscLabel) {
            const char *escText = "[ESC] ";
            escWidth = strlen(escText) * charWidth;
            int escX = boxX + paddingSide + lineWidth - escWidth;
            if (escX < labelX) escX = labelX;
            if (rowNeedsPaint) {
                tft->setCursor(escX, rowTop);
                tft->setTextColor(alcolor, bgcolor);
                tft->print(escText);
            }

            MenuOptions escItem("", "ESC", nullptr, true, false);
            escItem.setCoords(
                escX > 4 ? escX - 4 : 0, rowTop > 2 ? rowTop - 2 : 0, escWidth + 8, lineHeight + rowSpacing
            );
            t_menu.push_back(escItem);

            labelWidth -= escWidth + charWidth;
        }
#endif
        if (RES && !border) {
            if (i < (RES / (LH * _fm) + 1)) { labelWidth -= RES / (i + 1); }
            if (i >= (optionCount - (RES / (LH * _fm) + 1))) { labelWidth -= RES / (optionCount - i); }
        }
        if (labelWidth < 0) labelWidth = 0;
        int labelCharLimit = labelWidth / charWidth;
        if (labelCharLimit < 1) labelCharLimit = 1;

        char txt[labelCharLimit];
        snprintf(txt, sizeof(txt), "%-*s", labelCharLimit, opt[optionIndex].label.c_str());

        if (rowNeedsPaint) {
            tft->setCursor(labelX, rowTop);
            tft->setTextColor(color, bgcolor);
            tft->print(txt);
        }

        MenuOptions optItem(String(optionIndex), "", nullptr, true, optionIndex == index);
        optItem.setCoords(labelX, rowTop, 0 > labelWidth ? 0 : labelWidth, lineHeight + rowSpacing);
        t_menu.push_back(optItem);

        if (optionIndex == index) {
            coord.x = labelX;
            coord.y = rowTop;
            coord.size = labelCharLimit;
            coord.fgcolor = color;
            coord.bgcolor = bgcolor;
        }

        rowIndex++;
    }
#ifdef HAS_TOUCH
    if (showPageDown) { addNavLine("-- Page Down --", false, !partialRedraw); }
#endif
    if (partialRedraw) {
        tft->display(false);
        return coord;
    }
    if (rowIndex < rowsForHeight) {
        int rowLeft = boxX + paddingSide;
        while (rowIndex < rowsForHeight) {
            int rowTop = textStartY + rowIndex * (lineHeight + rowSpacing);
            tft->fillRect(rowLeft, rowTop, lineWidth, lineHeight, bgcolor);
            tft->setCursor(rowLeft, rowTop);
            tft->setTextColor(fgcolor, bgcolor);
            tft->print(' ');
            rowIndex++;
        }
    }
    TouchFooter(FGCOLOR);
    tft->display(false);

    return coord;
}
/***************************************************************************************
** Function name: drawMainMenuCarousel
** Description:   Carousel main-menu layout (CFG "Carousel main menu"): the
**                selected tile is large and sits dead-centre in the content
**                band between the version line and the description, with
**                its neighbours (wrap-around) as small squares to the
**                sides. Prev/Next rotate the carousel; only the three
**                visible tiles get touch coords. Returns false when the
**                panel is too small for the ring, so the caller can fall
**                back to the fixed grid.
**                The three slot rects never move, so a rotation repaints no
**                area to BGCOLOR: labels are written as fixed-width opaque
**                strings that overwrite the previous one in place, and a
**                tile body / outline is refilled only when its colour or
**                text size changes. The band is cleared only on a full
**                redraw (the panel has no canvas: clear-then-draw flickers).
***************************************************************************************/
// Attaky carousel colours. The side tiles use the website colourways (site CSS
// tokens: green #61c680, orange #f99963, purple #ae96d4, red #c72b2f, brown
// #d3b7a7, yellow #ffd400); the centre tile stays the theme's brand red.
static uint16_t attakySideTile(int index) {
    static const uint16_t palette[] = {0x6630, 0xFCCC, 0xACBA, 0xC145, 0xD5B4, 0xFEA0};
    const int n = static_cast<int>(sizeof(palette) / sizeof(palette[0]));
    return palette[((index % n) + n) % n];
}

static bool attakyCarouselColors() { return uiTheme == "Attaky" || uiTheme == "Attaky Dark"; }

// Black or white label, whichever reads on the given tile fill colour.
static uint16_t contrastingTextColor(uint16_t fill) {
    const int r = ((fill >> 11) & 0x1F) * 255 / 31;
    const int g = ((fill >> 5) & 0x3F) * 255 / 63;
    const int b = (fill & 0x1F) * 255 / 31;
    const int luma = (r * 299 + g * 587 + b * 114) / 1000;
    return luma > 140 ? BLACK : WHITE;
}

static String carouselLabel(const String &name, int maxChars) {
    String label = name;
    if (maxChars < 1) maxChars = 1;
    if (static_cast<int>(label.length()) > maxChars) label = label.substring(0, maxChars);
    const int pad = maxChars - label.length();
    String out;
    for (int k = 0; k < pad / 2; k++) out += ' ';
    out += label;
    for (int k = 0; k < pad - pad / 2; k++) out += ' ';
    return out;
}

static bool drawMainMenuCarousel(std::vector<MenuOptions> &opt, int index, bool fullRedraw) {
    const int n = opt.size();
    if (n < 3) return false; // the ring needs a centre plus two distinct neighbours

    const int topBand = 6 + 6 + _fp * LH + 8;             // version line, as in the grid
    const int descBand = 6 + LH * _fp;                    // description line (shared tail)
    const int areaH = tftHeight - topBand - descBand - 4; // touch footer ~4px
    if (areaH < 60) return false;

    const int cw = tftWidth * 46 / 100; // centre (selected) tile
    const int ch = areaH * 78 / 100;    // hugs the top edge, with room to breathe below
    const int sw = tftWidth * 19 / 100; // side (neighbour) tiles
    const int sh = sw;                  // squares — rectangles read as cluttered
    const int centreX = (tftWidth - cw) / 2;
    const int sideRoom = centreX; // space available on each side of the centre tile
    if (sw + 4 > sideRoom) return false;

    const int cy = topBand + (areaH - ch) / 2; // dead-centre of the content band
    const int sy = cy + (ch - sh) / 2;
    const int slx = (sideRoom - sw) / 2;
    const int srx = tftWidth - slx - sw;

    auto wrap = [&](int offset) -> int {
        int i = (index + offset) % n;
        if (i < 0) i += n;
        return i;
    };

    const int items[3] = {wrap(-1), index, wrap(1)};
    const int xs[3] = {slx, centreX, srx};
    const int ys[3] = {sy, cy, sy};
    const int ws[3] = {sw, cw, sw};
    const int hs[3] = {sh, ch, sh};

    // Per-slot paint state: what colour / text size the tile body was last
    // filled with. Reset on a full redraw so everything is painted once.
    static uint16_t lastColor[3];
    static int lastSize[3] = {-1, -1, -1};
    if (fullRedraw) {
        tft->fillRect(0, topBand - 2, tftWidth, areaH + 4, BGCOLOR);
        // The selected tile's drop shadow never moves: paint it once here,
        // never again on a rotation (it would overpaint the tile body).
        tft->fillRoundRect(centreX + 6, cy + 6, cw - 6, ch - 6, 5, DARKGREY);
        for (int k = 0; k < 3; k++) lastSize[k] = -1;
    }

    // Same text sizing the grid path derives per call (its maxIconTextSize is local)
    const int maxIconTextSize = tftHeight <= 135 ? _fm : _fg;
    for (int slot = 0; slot < 3; slot++) {
        ALIVIATE_TASK;
        const int i = items[slot];
        const int x = xs[slot], y = ys[slot], w = ws[slot], h = hs[slot];
        opt[i].x = x;
        opt[i].y = y;
        opt[i].w = w;
        opt[i].h = h;

#if defined(STICKY_MONOCHROME)
        uint16_t itemColor = BLACK;
        uint16_t selectedColor = BLACK;
#else
        uint16_t itemColor = opt[i].active ? opt[i].color : DARKGREY;
        uint16_t selectedColor = opt[i].active ? opt[i].color : LIGHTGREY;
#endif
        int f_size = maxIconTextSize;
        const int textLimit = w - 10;
        tft->setTextSize(f_size);
        if (static_cast<int>(opt[i].name.length()) * LW * f_size > textLimit && f_size > _fm) {
            f_size = _fm;
            tft->setTextSize(f_size);
        }
        if (static_cast<int>(opt[i].name.length()) * LW * f_size > textLimit && f_size > _fp) {
            f_size = _fp;
            tft->setTextSize(f_size);
        }

        // Attaky themes: the side tiles are filled with a website colourway each
        // (green / orange / purple / red / brown / yellow), the centre tile is the
        // theme accent. Other themes keep the outline side tiles.
        const bool cycling = attakyCarouselColors();
        const uint16_t sideFill = attakySideTile(i);
        const uint16_t bodyColor = slot == 1 ? selectedColor : (cycling ? sideFill : itemColor);
        const bool repaintBody = lastSize[slot] != f_size || lastColor[slot] != bodyColor;
        lastSize[slot] = f_size;
        lastColor[slot] = bodyColor;
        if (slot == 1) {
            // Selected tile: same visual language as the grid's selected icon
            const int innerW = w - 6;
            if (repaintBody) tft->fillRoundRect(x, y, innerW, h - 6, 5, selectedColor);
            tft->setTextColor(cycling ? contrastingTextColor(selectedColor) : BGCOLOR, selectedColor);
            tft->drawCentreString(
                carouselLabel(opt[i].name, (innerW - 10) / (LW * f_size)),
                x + innerW / 2,
                y + (h - 6) / 2 - LH * f_size / 2,
                1
            );
        } else if (cycling) {
            // Neighbour tile: solid website colourway with a label that reads on it
            if (repaintBody) {
                tft->fillRoundRect(x, y, w, h, 5, sideFill);
                tft->drawRoundRect(x, y, w, h, 5, contrastingTextColor(sideFill));
            }
            tft->setTextColor(contrastingTextColor(sideFill), sideFill);
            tft->drawCentreString(
                carouselLabel(opt[i].name, textLimit / (LW * f_size)),
                x + w / 2,
                y + h / 2 - LH * f_size / 2,
                1
            );
        } else {
            // Neighbour tiles: outline style like the grid's non-selected icons
            if (repaintBody) {
                tft->fillRoundRect(x + 2, y + 2, w - 4, h - 4, 5, BGCOLOR);
                tft->drawRoundRect(x, y, w, h, 5, itemColor);
                tft->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 5, itemColor);
            }
            tft->setTextColor(itemColor, BGCOLOR);
            tft->drawCentreString(
                carouselLabel(opt[i].name, textLimit / (LW * f_size)),
                x + w / 2,
                y + h / 2 - LH * f_size / 2,
                1
            );
        }
    }
    return true;
}

/***************************************************************************************
** Function name: drawMainMenu
** Description:   Função para desenhar e mostrar o menu principal
***************************************************************************************/
void drawMainMenu(std::vector<MenuOptions> &opt, int index, bool forceFullRedraw) {
    // Remembers which item was drawn as selected last time, so a plain selection move only
    // has to erase the old highlight and paint the new one instead of repainting every icon.
    // The grid layout (position/size per item) never changes between calls in the same
    // session, so all other icons stay pixel-identical and don't need to be touched.
    static int lastIndex = -1;

    uint8_t size = opt.size();
    if (size < 1) {
        displayRedStripe("No options available");
        return;
    }
    bool compactOneLine = tftHeight <= 90;
    int cols = compactOneLine ? 5 : 3; // Number of columns based on height
    int visibleItems = compactOneLine && size > cols ? cols : size;
    int rows = compactOneLine ? 1 : (size + cols - 1) / cols;             // Calculate rows needed
    int w = (tftWidth - 16) / cols;                                       // Width of each icon
    int h = (tftHeight - ((6 + 6 + _fp * LH + 6) + LH * _fp + 6)) / rows; // Height of each icon

    int maxIconTextSize = tftHeight <= 135 ? _fm : _fg;

    // The compact one-line ring reassigns every slot's item on each move, so it
    // always needs a full repaint; the fixed grid and the "Carousel main menu"
    // CFG layout (fixed slot rects, in-place opaque relabel) update incrementally.
    bool fullRedraw =
        forceFullRedraw || compactOneLine || lastIndex < 0 || lastIndex >= static_cast<int>(size);
    int prevIndex = lastIndex;
    lastIndex = index;

    for (int i = 0; i < size; ++i) opt[i].resetCoords();

    // Carousel layout (CFG "Carousel main menu"): selected tile centered and
    // enlarged, neighbours smaller to the sides. Falls back to the fixed grid
    // when the carousel renderer says the panel cannot fit the ring.
    if (!(menuCarousel && !compactOneLine && drawMainMenuCarousel(opt, index, fullRedraw))) {
        for (int slot = 0; slot < visibleItems; ++slot) {
            ALIVIATE_TASK;
            int i = slot;
            if (compactOneLine && size > cols) {
                int centerSlot = cols / 2;
                i = (index + slot - centerSlot + size) % size;
            }

            int col = slot % cols;
            int row = compactOneLine ? 0 : slot / cols;
            int y = (6 + 6 + _fp * LH + 8) + row * h;
            int xOffset = 0;

            // Última linha incompleta: centralizar
            if (!compactOneLine && row == rows - 1 && (size % cols) != 0 && (size % cols) < cols) {
                int itemsInLastRow = size % cols;
                int totalWidthUsed = itemsInLastRow * w;
                xOffset = ((tftWidth - 16) - totalWidthUsed) / 2;
            }

            int x = 8 + xOffset + col * w;

            opt[i].x = x;
            opt[i].y = y;
            opt[i].w = w;
            opt[i].h = h;
            // Serial.printf("Menu Name: %s, x=%d, y=%d, w=%d, h=%d\n", opt[i].name, opt[i].x, opt[i].y,
            // opt[i].w, opt[i].h); // Debug purpose

            if (!fullRedraw && i != index && i != prevIndex) continue;

#if defined(STICKY_MONOCHROME)
            uint16_t itemColor = BLACK;
            uint16_t selectedColor = BLACK;
#else
            uint16_t itemColor = opt[i].active ? opt[i].color : DARKGREY;
            uint16_t selectedColor = opt[i].active ? opt[i].color : LIGHTGREY;
#endif
            int f_size = maxIconTextSize;
            const int textLimit = w - 10;
            tft->setTextSize(f_size);
            if (static_cast<int>(opt[i].name.length()) * LW * f_size > textLimit && f_size > _fm) {
                f_size = _fm;
                tft->setTextSize(f_size);
            }
            if (static_cast<int>(opt[i].name.length()) * LW * f_size > textLimit && f_size > _fp) {
                f_size = _fp;
                tft->setTextSize(f_size);
            }

            if (i == index) {
                // Selected item
                tft->fillRoundRect(x + 6, y + 6, w - 6, h - 6, 5, DARKGREY);
                tft->fillRoundRect(x, y, w - 6, h - 6, 5, selectedColor);
                tft->setTextColor(BGCOLOR, selectedColor);
                // Draw text in the center of the icon
                tft->drawCentreString(opt[i].name, x + (w - 6) / 2, y + (h - 6) / 2 - LH * f_size / 2, 1);
            } else {
                int drawX = x;
                int drawY = y;
                int drawW = w;
                int drawH = h;
                if (compactOneLine) {
                    int insetY = h > 20 ? 4 : 2;
                    tft->fillRoundRect(x, y, w, h, 5, BGCOLOR);
                    drawY += insetY;
                    drawH -= 2 * insetY;
                    if (drawH < 8) {
                        drawY = y;
                        drawH = h;
                    }
                }
                // Clear residue from previous selected state: top-left (button) and bottom-right (shadow)
                tft->fillRect(x, y, 4, 4, BGCOLOR);
                tft->fillRect(x + w - 4, y + h - 4, 4, 4, BGCOLOR);
                // Non-selected item
                tft->drawRoundRect(drawX, drawY, drawW, drawH, 5, BGCOLOR);
                tft->drawRoundRect(drawX + 1, drawY + 1, drawW - 2, drawH - 2, 5, BGCOLOR);
                tft->drawRoundRect(drawX + 2, drawY + 2, drawW - 4, drawH - 4, 5, BGCOLOR);
                tft->fillRoundRect(drawX + 3, drawY + 3, drawW - 6, drawH - 6, 5, BGCOLOR);
                tft->drawRoundRect(drawX + 3, drawY + 3, drawW - 6, drawH - 6, 5, itemColor);
                tft->setTextColor(itemColor, BGCOLOR);
                // Draw text in the center of the icon
                tft->drawCentreString(opt[i].name, drawX + drawW / 2, drawY + drawH / 2 - LH * f_size / 2, 1);
            }
            // tft->drawRect(opt[i].x,opt[i].y,opt[i].w,opt[i].h,BLUE); // debug purpose
        }
    } // end of the fixed-grid slot loop (skipped when the carousel drew)

    tft->setTextSize(_fp);
    tft->setTextColor(FGCOLOR, BGCOLOR);
    // Draw the description of the selected item (always changes with the
    // selection) as a fixed-width opaque string: it overwrites the previous
    // one in place, no clear-then-draw blink on the canvasless panels.
    if (fullRedraw) tft->fillRect(10, tftHeight - (6 + LH * _fp), tftWidth - 20, LH * _fp, BGCOLOR);
    tft->drawCentreString(
        carouselLabel(opt[index].text, (tftWidth - 20) / (LW * _fp)),
        tftWidth / 2,
        tftHeight - (6 + LH * _fp),
        1
    );
    if (fullRedraw) {
        // Draw Launcher version and battery value
        // Short panels have no room for the version next to the battery gauge.
        if (panelHeight() < 200) tft->drawString("Launcher", 12 + RES, 12);
        else tft->drawString("Launcher " + String(LAUNCHER), 12 + RES, 12);
        tft->setTextSize(maxIconTextSize);
        drawDeviceBorder();
        TouchFooter();
    }
    drawStatusIcons(fullRedraw);
    tft->display(false);
}

/***************************************************************************************
** Function name: drawStatusIcons
** Description:   Repaints the battery/wifi icons of the main menu header when their state
**                 changed (or always, after a full redraw). Returns true if anything was drawn.
***************************************************************************************/
bool drawStatusIcons(bool reset) {
    static int bat = 0;
    static bool chg = false;
    static bool wifi = false;
    if (reset) {
        bat = 0;
        wifi = false;
    }
    bool changed = false;
    int _bat = getBattery();
    bool _chg = isCharging();
    if ((bat != _bat || chg != _chg) && _bat > 0) {
        drawBatteryStatus(_bat, _chg);
        bat = _bat;
        chg = _chg;
        changed = true;
    }
    bool _wifi = launcherWifiIsConnected();
    if (_wifi && wifi != _wifi) {
        drawWifiStatus(bat > 0);
        changed = true;
    }
    wifi = _wifi;
    return changed;
}
/***************************************************************************************
** Function name: launcherBootAppShortcuts
** Description:   Lazily builds and caches the boot shortcut cards (one per installed
**                 app). Shared by initDisplay (drawing) and the bootscreen input loop
**                 (touch hit-testing), so both sides agree on labels/coordinates.
***************************************************************************************/
std::vector<MenuOptions> &launcherBootAppShortcuts() {
    static std::vector<MenuOptions> shortcuts;
    static bool built = false;
    if (!built) {
        for (const LauncherAppMetadata &app : launcherListInstalledApps()) {
            String label = app.label;
            String icon = (app.name.isEmpty() ? app.label : app.name).substring(0, 5);
            icon.toUpperCase();
            shortcuts.push_back({icon, "", [label]() { launcherBootAppByLabel(label.c_str()); }});
        }
        built = true;
    }
    return shortcuts;
}

/***************************************************************************************
** Function name: drawBootAppShortcuts
** Description:   Draws a row of cards with each installed app's initials at the top of
**                 the bootscreen, with its keyboard digit shortcut in the top-left
**                 corner, so a tap/keypress boots that app directly. Returns the total
**                 height, in pixels, occupied by the cards.
***************************************************************************************/
int drawBootAppShortcuts(std::vector<MenuOptions> &opt) {
    uint8_t size = opt.size();

    if (size < 1) return 0;

#if defined(USE_CARDKB2) && !defined(HAS_TOUCH)
    if (!CardKB2Installed) return 0;
#endif

    int boxH = LH * _fm + 8;
    int minBoxW = boxH * 2; // keep the card proportional to its (now taller) height
    int maxCols = (tftWidth - 8) / minBoxW;
    if (maxCols < 1) maxCols = 1;
    if (maxCols > size) maxCols = size;
    int boxW = (tftWidth - 8) / maxCols;
    int y = 4;

    // Only as many characters as actually fit the card, so names never overlap
    // when several apps are installed and the cards get narrow.
    int maxNameChars = (boxW - 6) / (LW * _fm);
    if (maxNameChars < 1) maxNameChars = 1;

    for (int i = 0; i < size; ++i) {
        int col = i % maxCols;
        int row = i / maxCols;
        int x = 4 + col * boxW;
        int by = y + row * (boxH + 2);
        opt[i].setCoords(x, by, boxW - 2, boxH);

        // tft->fillRoundRect(x, by, boxW - 2, boxH, 3, BGCOLOR);
        tft->drawRoundRect(x, by, boxW - 2, boxH, 3, FGCOLOR);

        String name = opt[i].name;
        if (static_cast<int>(name.length()) > maxNameChars) name = name.substring(0, maxNameChars);
        tft->setTextSize(_fm);
        tft->setTextColor(FGCOLOR, BGCOLOR);
        tft->drawCentreString(name, x + (boxW - 2) / 2, by + boxH / 2 - (LH * _fm) / 2, 1);

        if (i < 10) { // Only the first 10 apps have a keyboard digit shortcut (1..9,0)
            String shortcutLabel = (i == 9) ? "0" : String(i + 1);
            tft->setTextSize(_fp);
            tft->setTextColor(ALCOLOR, BGCOLOR);
            tft->drawString(shortcutLabel, x + 2, by + 1);
        }
    }

    int rows = (size + maxCols - 1) / maxCols;
    return y + rows * (boxH + 2);
}
void drawDeviceBorder() {
    tft->drawRoundRect(5, 5, tftWidth - 10, tftHeight - 10, 5, FGCOLOR);
    tft->drawLine(5, (6 + 6 + _fp * LH + 5), tftWidth - 6, (6 + 6 + _fp * LH + 5), FGCOLOR);
}

void drawWifiStatus(bool hasBattery) {
    const int size = LH * _fp;
    int u = size / 4;
    if (u < 1) u = 1;
    const int gap = 4;
    (void)hasBattery; // the gauge no longer carries a percentage beside it
    int batteryLeft = tftWidth - 5 - 40 - RES;
    int cx = batteryLeft - gap - 3 * u;
    int by = 7 + (_fp * LH + 9) / 2 + u;
    int dot = u < 2 ? 2 : u;
    tft->fillRect(cx - 3 * u - 1, 6, 6 * u + 3, 4 * u + dot + 2, BGCOLOR);
    int thick = size / 8;
    if (thick < 1) thick = 1;
    for (int k = 1; k <= 3; ++k) {
        int hw = k * u;
        int apexY = by - k * u - u + 2;
        int drop = u;
        for (int t = 0; t < thick; ++t) {
            tft->drawLine(cx - hw, apexY + drop + t, cx, apexY + t, FGCOLOR);
            tft->drawLine(cx, apexY + t, cx + hw, apexY + drop + t, FGCOLOR);
        }
    }
    tft->fillRect(cx - dot / 2, by - dot / 2 + 2, dot, dot, FGCOLOR);
}

void drawBatteryStatus(uint8_t bat, bool charging) {
    tft->drawRoundRect(tftWidth - 42 - RES, 7, 34, _fp * LH + 9, 2, FGCOLOR);
    // Four discrete cells (no percentage text): 1-25% lights one cell,
    // 26-50% two, and so on. Every cell and gap is painted in its final
    // colour on each call -- no clear-then-fill pass, so a level change
    // never blinks on the canvasless panels. 4 x 6px cells + 3 x 2px gaps
    // fill the 30px interior exactly.
    const int x0 = tftWidth - 40 - RES, cellH = _fp * LH + 5;
    const int lit = bat == 0 ? 0 : (bat >= 100 ? 4 : (bat + 24) / 25);
    for (int i = 0; i < 4; i++) {
        tft->fillRect(x0 + i * 8, 9, 6, cellH, i < lit ? FGCOLOR : BGCOLOR);
        if (i < 3) tft->fillRect(x0 + i * 8 + 6, 9, 2, cellH, BGCOLOR);
    }
    if (!charging) return;
    // Lightning bolt centred on the gauge. Its body takes the opposite colour of the bar
    // under the centre and a halo in the other colour outlines it over the rest of the bar.
    const int cx = tftWidth - 25 - RES;
    const int t = 10, b = 12 + _fp * LH, cy = (t + b) / 2;
    const int u = (_fp * LH + 5) / 5;
    const bool full = lit > 2; // both centre cells lit
    const uint16_t halo = full ? FGCOLOR : BGCOLOR;
    const uint16_t body = full ? BGCOLOR : FGCOLOR;
    const int8_t offs[][2] = {
        {-2, 0 },
        {2,  0 },
        {0,  -1},
        {0,  1 },
        {0,  0 }
    };
    for (const auto &o : offs) {
        uint16_t c = (o[0] || o[1]) ? halo : body;
        const int x = cx + o[0], y = o[1];
        tft->fillTriangle(x + u, t + y, x - 2 * u, cy + 1 + y, x, cy + 1 + y, c);
        tft->fillTriangle(x - u, b + y, x + 2 * u, cy - 1 + y, x, cy - 1 + y, c);
    }
}

/*********************************************************************
**  Function: loopOptions
**  Where you choose among the options in menu
**********************************************************************/
int loopOptions(
    std::vector<Option> &options, bool bright, uint16_t al, uint16_t bg, bool border, int index,
    const String &title
) {
    bool redraw = true;
    bool exit = false;
    bool firstDraw = true;
#if defined(HAS_TOUCH)
    bool escRequested = false; // set only by the explicit [ESC] label (touch, border==false)
#endif
    log_i("Number of options: %d", options.size());
    int numOpt = options.size() - 1;
    Opt_Coord coord;
    std::vector<MenuOptions> list;
    int max_idx = 0;
    int min_idx = 255;
    LongPressTmp = launcherMillis();
    while (1) {
        if (redraw) {
            list = {};
            bool wasFirstDraw = firstDraw;
            coord = drawOptions(index, options, list, al, bg, border, firstDraw, title);
            firstDraw = false;
#if defined(E_PAPER_DISPLAY) && defined(USE_M5GFX)
            M5.Display.setEpdMode(epd_mode_t::epd_text);
#endif
            max_idx = 0;
            min_idx = MAXFILES;
            int tmp = 0;
            for (auto item : list) {
                if (item.name != "") {
                    tmp = item.name.toInt();
                    // Serial.print(tmp); //Serial.print(" ");
                    if (tmp > max_idx) max_idx = tmp;
                    if (tmp < min_idx) min_idx = tmp;
                }
            }
            if (bright) { setBrightness(100 * (numOpt - index) / numOpt, false); }

            redraw = false;
        }
        if (index >= 0 && index < static_cast<int>(options.size())) {
            String txt = options[index].label;
            displayScrollingText(txt, coord);
        }

#if defined(HAS_ENCODER) || defined(HAS_TOUCH) || defined(HAS_KEYBOARD)
#if defined(HAS_TOUCH)
        if (touchPoint.pressed) {
            for (auto item : list) {
                if (item.contain(touchPoint.x, touchPoint.y)) {
                    resetGlobals();
                    if (item.name == "") {
                        if (item.text == "ESC") {
                            escRequested = true;
                        } else {
                            if (item.text == "+") index = max_idx + 1;
                            if (item.text == "-") index = min_idx - 1;
                            if (index < 0) index = 0;
                            // Serial.printf("\nPressed [%s], next index: %d\n",item.text,index);
                            redraw = true;
                        }
                        break;
                    } else {
                        if (index == item.name.toInt()) SelPress = true;
                        else redraw = true;
                        index = item.name.toInt();
                        break;
                    }
                }
            }
            touchPoint.pressed = false;
        }
#endif
        if (check(PrevPress) || check(UpPress)) {
            if (index == 0) index = options.size() - 1;
            else if (index > 0) index--;
            redraw = true;
        }
#else
        if (LongPress || PrevPress) {
            if (!LongPress) {
                LongPress = true;
                LongPressTmp = launcherMillis();
            }
            if (LongPress && launcherMillis() - LongPressTmp < 700) {
                if (!PrevPress) {
                    AnyKeyPress = false;
                    if (index == 0) index = options.size() - 1;
                    else if (index > 0) index--;
                    LongPress = false;
                    redraw = true;
                }
                if (launcherMillis() - LongPressTmp > 200)
                    tft->drawArc(
                        tftWidth / 2,
                        tftHeight / 2,
                        25,
                        15,
                        0,
                        360 * (launcherMillis() - (LongPressTmp + 200)) / 500,
                        FGCOLOR - 0x1111,
                        BGCOLOR
                    );
                if (launcherMillis() - LongPressTmp > 700) { // longpress detected to exit
                    LongPress = false;
                    check(PrevPress);
                    exit = true;
                    break;
                } else goto WAITING;
            }
        }
#if defined(HAS_5_BUTTONS) || defined(USE_CARDKB2)
        if (check(UpPress)) {
            if (index == 0) index = options.size() - 1;
            else if (index > 0) index--;
            redraw = true;
        }
#endif
#endif
    WAITING:
        /* DW Btn to next item */
        if (check(NextPress) || check(DownPress)) {
            index++;
            if ((index + 1) > options.size()) index = 0;
            redraw = true;
        }

        /* Select and run function */
        if (check(SelPress)) {
            drawOptionsErase(coord);
            options[index].operation();
            break;
        }

#if defined(HAS_TOUCH)
        // EscPress (L1/R1, gamepad B/L1/R1, BOOT, keyboard Fn+Del) must also
        // close border==false lists (SD browser etc.), not only the touch
        // [ESC] label; button-first devices have no other way back.
        if (check(EscPress) || escRequested || returnToMenu || exit) return -1;
#else
        if (check(EscPress) || returnToMenu || exit) return -1;
#endif
    }

#if defined(E_PAPER_DISPLAY) && defined(USE_M5GFX)
    M5.Display.setEpdMode(epd_mode_t::epd_fast);
#endif
    return index;
}

/*********************************************************************
**  Function: loopVersions
**  Where you choose which version to install/download **
**********************************************************************/
void loopVersions(const String &_fid) {
    JsonDocument item = getVersionInfo(_fid);
    if (item.isNull()) { return; }
    int versionIndex = 0;
    const char *name = item["name"];
    const char *author = item["author"];
    const char *fid = item["fid"];
    const bool star = item["star"].as<bool>();
    JsonArray versions = item["versions"];
    bool redraw = true;

    LongPressTmp = launcherMillis();
    resetGlobals();
    while (1) {
        if (returnToMenu) break; // Stops the loop to get back to Main menu

        JsonObject Version = versions[versionIndex];
        const char *version = Version["version"];
        const char *published_at = Version["published_at"];
        const char *file = Version["file"];
        if (redraw) {
            displayCurrentVersion(
                String(name), String(author), String(version), String(published_at), versionIndex, versions
            );
            redraw = false;
            tft->display(false);
            resetGlobals();
        }
        /* DW Btn to next item */
        if (check(NextPress)) {
            versionIndex++;
            if (versionIndex > versions.size() - 1) versionIndex = 0;
            redraw = true;
        }

        /* UP Btn go back to FW menu and ´<´ go to previous version item */

#if defined(HAS_ENCODER) || defined(HAS_TOUCH) || defined(HAS_KEYBOARD)
        /* UP Btn go to previous item */
        if (check(PrevPress)) {
            versionIndex--;
            if (versionIndex < 0) versionIndex = versions.size() - 1;
            redraw = true;
        }

#else // Esc logic is holding previous btn fot 1 second +-
        if (LongPress || PrevPress) {
            if (!LongPress) {
                LongPress = true;
                LongPressTmp = launcherMillis();
            }
            if (LongPress && launcherMillis() - LongPressTmp < 800) {
            WAITING:
                vTaskDelay(10 / portTICK_PERIOD_MS);
                if (!PrevPress && launcherMillis() - LongPressTmp < 200) {
                    AnyKeyPress = false;
                    if (versionIndex == 0) versionIndex = versions.size() - 1;
                    else if (versionIndex > 0) versionIndex--;
                    LongPress = false;
                    redraw = true;
                }
                if (!PrevPress && launcherMillis() - LongPressTmp > 200) {
                    check(PrevPress);
                    redraw = true;
                    LongPress = false;
                    goto EXIT_CHECK;
                }
                if (launcherMillis() - LongPressTmp > 200)
                    tft->drawArc(
                        tftWidth / 2,
                        tftHeight / 2,
                        25,
                        15,
                        0,
                        360 * (launcherMillis() - (LongPressTmp + 200)) / 500,
                        FGCOLOR - 0x1111,
                        BGCOLOR
                    );
                if (launcherMillis() - LongPressTmp > 700) { // longpress detected to exit
                    returnToMenu = true;
                    check(PrevPress);
                    goto SAIR;
                } else goto WAITING;
            }
        EXIT_CHECK:
            yield();
        }

#endif
        if (check(EscPress)) { goto SAIR; }

        /* Select to install */
        if (check(SelPress)) {

            // Definição da matriz "Options"
            options = {
                {"OTA Install", [=]() {
                     installFirmwareFromManifest(
                         String(fid), String(version), String(name) + " - " + String(version)
                     );
                 }}
            };
            if (sdcardMounted) {
                options.push_back({"Download->SD", [=]() {
                                       downloadFirmware(
                                           String(fid),
                                           String(file),
                                           String(name) + "." + String(version).substring(0, 10),
                                           dwn_path,
                                           String(version)
                                       );
                                   }});
                options.push_back({"Add to Favorite", [=] {
                                       JsonObject fav = favorite.add<JsonObject>();
                                       fav["name"] =
                                           String(name) + " - " + String(author) + " (" + ota_tag + ")";
                                       fav["fid"] = _fid;
                                       fav["link"] = "";
                                       saveConfigs();
                                   }});
            }
            options.push_back({"Back to List", [=]() { returnToMenu = true; }});

            loopOptions(options);
            // On fail installing will run the following line
            redraw = true;
        }
    }

SAIR:
#ifndef E_PAPER_DISPLAY
    tft->fillScreen(BGCOLOR);
#endif
    returnToMenu = false;
}

/*********************************************************************
**  Function: loopFirmware
**  Where you choose which Firmware to see more data
**********************************************************************/
void loopFirmware(bool isUpdate) {
    int _page = current_page;
    String order_by = "downloads";
    String query = "";
    bool star = false;
    bool refine = false;
    bool refined = false;
    int index = 0;

RESTART:
    currentIndex = -1;
    if (isUpdate && index > 0) {
        checkForUpdates();
    } else if (_page != current_page || refined) {
        GetJsonFromLauncherHub(current_page, order_by, star, query);
        index = 1;
    }
    options = {};
    int items = doc["page_size"].as<int>();
    int page = doc["page"].as<int>();
    if (total_firmware < (page * items)) {
        if (page == 1) items = total_firmware;
        else items = total_firmware - items * (page - 1);
    }
    options.push_back({"[Refine Search]", [&]() { refine = true; }, ALCOLOR});

    if (sdcardMounted && !doc["items"][0]["file"].as<String>().isEmpty() && isUpdate) {
        options.push_back(
            {"[Update all]",
             [=]() {
                 int count = (int)doc["items"].size();
                 for (int i = 0; i < count; i++) {
                     String fid = doc["items"][i]["fid"].as<String>();
                     String file = doc["items"][i]["file"].as<String>();
                     String name = doc["items"][i]["name"].as<String>();
                     String ver = doc["items"][i]["version"].as<String>();
                     downloadFirmware(fid, file, name + "." + ver.substring(0, 10), dwn_path, ver, true);
                     if (returnToMenu) break;
                 }
             },
             ALCOLOR}
        );
    }

    if (current_page > 1) {
        // Volta uma página
        options.push_back({"[Previous Page]", [=]() { current_page -= 1; }, ALCOLOR});
    }
    for (int i = 0; i < items; i++) {
        bool stared = doc["items"][i]["star"].as<bool>();
        String txt =
            doc["items"][i]["name"].as<String>() + " (" + doc["items"][i]["author"].as<String>() + ")";
        options.push_back({txt, [=]() { currentIndex = i; }, stared ? FGCOLOR - 0x1111 : FGCOLOR});
    };
    if (total_firmware > doc["page_size"].as<int>() * current_page) {
        // Avança uma pagina
        options.push_back({"[Next Page]", [=]() { current_page += 1; }, ALCOLOR});
    }
    options.push_back({"[Main Menu]", [=]() { returnToMenu = true; }, ALCOLOR});

    tft->fillScreen(BGCOLOR);
    resetGlobals();
    index = loopOptions(options, false, FGCOLOR, BGCOLOR, false, index);
    if (currentIndex >= 0) loopVersions(doc["items"][currentIndex]["fid"].as<String>());
    if (refine) {
        refine = false;
        std::vector<Option> opt = {
            {"Order by downloads",
             [&]() {
                 order_by = "downloads";
                 refined = true;
             }, order_by == "downloads" ? FGCOLOR : NO_COLOR},
            {"Order by name",
             [&]() {
                 order_by = "name";
                 refined = true;
             }, order_by == "name" ? FGCOLOR : NO_COLOR},
            {"Order by latest",
             [&]() {
                 order_by = "date";
                 refined = true;
             }, order_by == "date" ? FGCOLOR : NO_COLOR},
            {star == true ? "[x] Starred Only" : "[ ] Starred Only",
             [&]() {
                 star = !star;
                 refined = true;
             }},
            {"Text Search",
             [&]() {
                 String _q = keyboard(query, 76, "Search Firmware");
                 if (_q != String(KEY_ESCAPE)) {
                     query = _q;
                     refined = true;
                 }
             }},
            {"Back to list", [&]() { yield(); }}
        };
        resetGlobals();
        loopOptions(opt);
    }
    if (!returnToMenu && index >= 0) goto RESTART;
    doc.clear();
    RAM_LOG("firmwareList-doc-cleared");
}

/*********************************************************************
**  Function: tftprintln
**  similar to tft->println(), but allows to include margin
**********************************************************************/
void tftprintln(const String &txt, int margin, int numlines) {
    String rem = txt; // working copy: consumed line by line below
    int size = rem.length();
    if (numlines == 0) numlines = (tftHeight - 2 * margin) / (tft->getTextSize() * 8);
    int nchars = (tftWidth - 2 * margin) / (6 * tft->getTextSize()); // 6 pixels of width fot a letter size 1
    int x = tft->getCursorX();
    int start = 0;
    while (size > 0 && numlines > 0) {
        if (tft->getCursorX() < margin) tft->setCursor(margin, tft->getCursorY());
        nchars = (tftWidth - tft->getCursorX() - margin) /
                 (6 * tft->getTextSize()); // 6 pixels of width fot a letter size 1
        tft->println(rem.substring(0, nchars));
        rem = rem.substring(nchars);
        size -= nchars;
        numlines--;
    }
}
/*********************************************************************
**  Function: tftprintln
**  similar to tft->println(), but allows to include margin
**********************************************************************/
void tftprint(const String &txt, int margin, int numlines) {
    String rem = txt; // working copy: consumed line by line below
    int size = rem.length();
    if (numlines == 0) numlines = (tftHeight - 2 * margin) / (tft->getTextSize() * 8);
    int nchars = (tftWidth - 2 * margin) / (6 * tft->getTextSize()); // 6 pixels of width fot a letter size 1
    int x = tft->getCursorX();
    int start = 0;
    bool prim = true;
    while (size > 0 && numlines > 0) {
        if (!prim) { tft->println(); }
        if (tft->getCursorX() < margin) tft->setCursor(margin, tft->getCursorY());
        nchars = (tftWidth - tft->getCursorX() - margin) /
                 (6 * tft->getTextSize()); // 6 pixels of width fot a letter size 1
        tft->print(rem.substring(0, nchars));
        rem = rem.substring(nchars);
        size -= nchars;
        numlines--;
        prim = false;
    }
}

/***************************************************************************************
** Function name: getComplementaryColor
** Description:   Get simple complementary color in RGB565 format
***************************************************************************************/
uint16_t getComplementaryColor(uint16_t color) {
    int r = 31 - ((color >> 11) & 0x1F);
    int g = 63 - ((color >> 5) & 0x3F);
    int b = 31 - (color & 0x1F);
    return (r << 11) | (g << 5) | b;
}
