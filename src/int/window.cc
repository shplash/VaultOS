#include "int/window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/game.h"
#include "int/datafile.h"
#include "int/intlib.h"
#include "int/memdbg.h"
#include "int/mousemgr.h"
#include "int/movie.h"
#include "platform_compat.h"
#include "plib/color/color.h"
#include "plib/db/db.h"
#include "plib/gnw/button.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

typedef enum ManagedButtonMouseEvent {
    MANAGED_BUTTON_MOUSE_EVENT_BUTTON_DOWN,
    MANAGED_BUTTON_MOUSE_EVENT_BUTTON_UP,
    MANAGED_BUTTON_MOUSE_EVENT_ENTER,
    MANAGED_BUTTON_MOUSE_EVENT_EXIT,
    MANAGED_BUTTON_MOUSE_EVENT_COUNT,
} ManagedButtonMouseEvent;

typedef enum ManagedButtonRightMouseEvent {
    MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_DOWN,
    MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_UP,
    MANAGED_BUTTON_RIGHT_MOUSE_EVENT_COUNT,
} ManagedButtonRightMouseEvent;

typedef struct ManagedButton {
    int btn;
    int width;
    int height;
    int x;
    int y;
    int flags;
    int field_18;
    char name[32];
    Program* program;
    unsigned char* pressed;
    unsigned char* normal;
    unsigned char* hover;
    void* field_4C;
    void* field_50;
    int procs[MANAGED_BUTTON_MOUSE_EVENT_COUNT];
    int rightProcs[MANAGED_BUTTON_RIGHT_MOUSE_EVENT_COUNT];
    ManagedButtonMouseEventCallback* mouseEventCallback;
    ManagedButtonMouseEventCallback* rightMouseEventCallback;
    void* mouseEventCallbackUserData;
    void* rightMouseEventCallbackUserData;
} ManagedButton;

typedef struct ManagedWindow {
    char name[32];
    int window;
    int width;
    int height;
    Region** regions;
    int currentRegionIndex;
    int regionsLength;
    int field_38;
    ManagedButton* buttons;
    int buttonsLength;
    int field_44;
    int field_48;
    int field_4C;
    int field_50;
    float field_54;
    float field_58;
} ManagedWindow;

static bool checkRegion(int windowIndex, int mouseX, int mouseY, int mouseEvent);
static bool checkAllRegions();
static void doRegionRightFunc(Region* region, int a2);
static void doRegionFunc(Region* region, int a2);
static void doButtonOn(int btn, int keyCode);
static void doButtonProc(int btn, int mouseEvent);
static void doButtonOff(int btn, int keyCode);
static void doButtonPress(int btn, int keyCode);
static void doButtonRelease(int btn, int keyCode);
static void doRightButtonPress(int btn, int keyCode);
static void doRightButtonProc(int btn, int mouseEvent);
static void doRightButtonRelease(int btn, int keyCode);
static void setButtonGFX(int width, int height, unsigned char* normal, unsigned char* pressed, unsigned char* a5);
static void redrawButton(ManagedButton* button);
static void windowRemoveProgramReferences(Program* program);

// 0x50868C
static int holdTime = 250;

// 0x508690
static int checkRegionEnable = 1;

// 0x508694
static int winTOS = -1;

// 0x508698
static int currentWindow = -1;

// 0x50875C
static int numInputFunc = 0;

// 0x66B790
static int winStack[MANAGED_WINDOW_COUNT];

// 0x66B7D0
static char alphaBlendTable[64 * 256];

// 0x66F7D0
static ManagedWindow windows[MANAGED_WINDOW_COUNT];

// 0x66FD90
static WindowInputHandler** inputFunc;

// 0x66FD94
static int currentHighlightColorR;

// 0x66FD98
static ManagedWindowCreateCallback* createWindowFunc;

// 0x66FD9C
static int currentFont;

// 0x66FDA0
static ManagedWindowSelectFunc* selectWindowFunc;

// 0x66FDA4
static int xres;

// 0x66FDA8
static ButtonCallback* soundDisableFunc;

// 0x66FDAC
static DisplayInWindowCallback* displayFunc;

// 0x66FDB0
static WindowDeleteCallback* deleteWindowFunc;

// 0x66FDB4
static ButtonCallback* soundPressFunc;

// 0x66FDB8
static ButtonCallback* soundReleaseFunc;

// 0x66FDBC
static int currentTextColorG;

// 0x66FDC0
static int yres;

// 0x66FDC4
static int currentTextColorB;

// 0x66FDC8
static int currentTextFlags;

// 0x66FDCC
static int currentTextColorR;

// 0x66FDD0
static int currentHighlightColorG;

// 0x66FDD4
static int currentHighlightColorB;

static bool validCurrentWindow()
{
    return currentWindow >= 0 && currentWindow < MANAGED_WINDOW_COUNT
        && windows[currentWindow].window != -1;
}

static int clampColorComponent(float value)
{
    if (!(value >= 0.0f)) {
        return 0;
    }
    if (value > 1.0f) {
        return 31;
    }
    return (int)(value * 31.0f);
}

static int colorIndexFromRgb(float r, float g, float b)
{
    return (clampColorComponent(r) << 10) | (clampColorComponent(g) << 5) | clampColorComponent(b);
}

// 0x4A2C60
int windowGetFont()
{
    return currentFont;
}

// 0x4A2C68
int windowSetFont(int a1)
{
    currentFont = a1;
    text_font(a1);
    return 1;
}

// 0x4A2C78
void windowResetTextAttributes()
{
    // NOTE: Uninline.
    windowSetTextColor(1.0, 1.0, 1.0);

    // NOTE: Uninline.
    windowSetTextFlags(0x2000000 | 0x10000);
}

// 0x4A2CA0
int windowGetTextFlags()
{
    return currentTextFlags;
}

// 0x4A2CA8
int windowSetTextFlags(int a1)
{
    currentTextFlags = a1;
    return 1;
}

// 0x4A2CB4
unsigned char windowGetTextColor()
{
    return colorTable[((currentTextColorR & 31) << 10) | ((currentTextColorG & 31) << 5) | (currentTextColorB & 31)];
}

// 0x4A2CD8
unsigned char windowGetHighlightColor()
{
    return colorTable[((currentHighlightColorR & 31) << 10) | ((currentHighlightColorG & 31) << 5) | (currentHighlightColorB & 31)];
}

// 0x4A2CFC
int windowSetTextColor(float r, float g, float b)
{
    currentTextColorR = clampColorComponent(r);
    currentTextColorG = clampColorComponent(g);
    currentTextColorB = clampColorComponent(b);

    return 1;
}

// 0x4A2D3C
int windowSetHighlightColor(float r, float g, float b)
{
    currentHighlightColorR = clampColorComponent(r);
    currentHighlightColorG = clampColorComponent(g);
    currentHighlightColorB = clampColorComponent(b);

    return 1;
}

// 0x4A2E0C
static bool checkRegion(int windowIndex, int mouseX, int mouseY, int mouseEvent)
{
    // TODO: Incomplete.
    return false;
}

// 0x4A3380
bool windowCheckRegion(int windowIndex, int mouseX, int mouseY, int mouseEvent)
{
    if (windowIndex < 0 || windowIndex >= MANAGED_WINDOW_COUNT
        || windows[windowIndex].window == -1 || windows[windowIndex].regions == NULL) {
        return false;
    }
    bool rc = checkRegion(windowIndex, mouseX, mouseY, mouseEvent);

    ManagedWindow* managedWindow = &(windows[windowIndex]);
    int v1 = managedWindow->field_38;

    for (int index = 0; index < managedWindow->regionsLength; index++) {
        Region* region = managedWindow->regions[index];
        if (region != NULL) {
            if (region->field_6C != 0) {
                region->field_6C = 0;
                rc = true;

                if (region->mouseEventCallback != NULL) {
                    region->mouseEventCallback(region, region->mouseEventCallbackUserData, 2);
                    if (v1 != managedWindow->field_38) {
                        return true;
                    }
                }

                if (region->rightMouseEventCallback != NULL) {
                    region->rightMouseEventCallback(region, region->rightMouseEventCallbackUserData, 2);
                    if (v1 != managedWindow->field_38) {
                        return true;
                    }
                }

                if (region->program != NULL && region->procs[2] != 0) {
                    executeProc(region->program, region->procs[2]);
                    if (v1 != managedWindow->field_38) {
                        return true;
                    }
                }
            }
        }
    }

    return rc;
}

// 0x4A34E4
bool windowRefreshRegions()
{
    int mouseX;
    int mouseY;
    mouse_get_position(&mouseX, &mouseY);

    int win = win_get_top_win(mouseX, mouseY);

    for (int windowIndex = 0; windowIndex < MANAGED_WINDOW_COUNT; windowIndex++) {
        ManagedWindow* managedWindow = &(windows[windowIndex]);
        if (managedWindow->window == win) {
            for (int regionIndex = 0; regionIndex < managedWindow->regionsLength; regionIndex++) {
                Region* region = managedWindow->regions != NULL ? managedWindow->regions[regionIndex] : NULL;
                if (region != NULL) {
                    region->rightProcs[3] = 0;
                }
            }

            int mouseEvent = mouse_get_buttons();
            return windowCheckRegion(windowIndex, mouseX, mouseY, mouseEvent);
        }
    }

    return false;
}

// 0x4A357C
static bool checkAllRegions()
{
    // 0x508760
    static int lastWin = -1;

    if (!checkRegionEnable) {
        return false;
    }

    int mouseX;
    int mouseY;
    mouse_get_position(&mouseX, &mouseY);

    int mouseEvent = mouse_get_buttons();
    int win = win_get_top_win(mouseX, mouseY);

    for (int windowIndex = 0; windowIndex < MANAGED_WINDOW_COUNT; windowIndex++) {
        ManagedWindow* managedWindow = &(windows[windowIndex]);
        if (managedWindow->window != -1 && managedWindow->window == win) {
            if (lastWin >= 0 && lastWin < MANAGED_WINDOW_COUNT && lastWin != windowIndex && windows[lastWin].window != -1 && windows[lastWin].regions != NULL) {
                ManagedWindow* managedWindow = &(windows[lastWin]);
                int v1 = managedWindow->field_38;

                for (int regionIndex = 0; regionIndex < managedWindow->regionsLength; regionIndex++) {
                    Region* region = managedWindow->regions[regionIndex];
                    if (region != NULL && region->rightProcs[3] != 0) {
                        region->rightProcs[3] = 0;
                        if (region->mouseEventCallback != NULL) {
                            region->mouseEventCallback(region, region->mouseEventCallbackUserData, 3);
                            if (v1 != managedWindow->field_38) {
                                return true;
                            }
                        }

                        if (region->rightMouseEventCallback != NULL) {
                            region->rightMouseEventCallback(region, region->rightMouseEventCallbackUserData, 3);
                            if (v1 != managedWindow->field_38) {
                                return true;
                            }
                        }

                        if (region->program != NULL && region->procs[3] != 0) {
                            executeProc(region->program, region->procs[3]);
                            if (v1 != managedWindow->field_38) {
                                return 1;
                            }
                        }
                    }
                }
                lastWin = -1;
            } else {
                lastWin = windowIndex;
            }

            return windowCheckRegion(windowIndex, mouseX, mouseY, mouseEvent);
        }
    }

    return false;
}

// 0x4A3770
void windowAddInputFunc(WindowInputHandler* handler)
{
    if (handler == NULL) {
        return;
    }
    for (int index = 0; index < numInputFunc; index++) {
        if (inputFunc[index] == NULL) {
            inputFunc[index] = handler;
            return;
        }
    }
    if (numInputFunc >= 1024) {
        return;
    }
    if (inputFunc != NULL) {
        inputFunc = (WindowInputHandler**)myrealloc(inputFunc, sizeof(*inputFunc) * (numInputFunc + 1), __FILE__, __LINE__);
    } else {
        inputFunc = (WindowInputHandler**)mymalloc(sizeof(*inputFunc), __FILE__, __LINE__);
    }
    inputFunc[numInputFunc] = handler;
    numInputFunc++;
}

// 0x4A3810
static void doRegionRightFunc(Region* region, int a2)
{
    if (region == NULL || a2 < 0 || a2 >= 4) {
        return;
    }
    int v1 = validCurrentWindow() ? windows[currentWindow].field_38 : 0;
    if (region->rightMouseEventCallback != NULL) {
        region->rightMouseEventCallback(region, region->rightMouseEventCallbackUserData, a2);
        if (!validCurrentWindow() || v1 != windows[currentWindow].field_38) {
            return;
        }
    }
    if (region->program != NULL && region->rightProcs[a2] != 0) {
        executeProc(region->program, region->rightProcs[a2]);
    }
}

// 0x4A3890
static void doRegionFunc(Region* region, int a2)
{
    if (region == NULL || a2 < 0 || a2 >= 4) {
        return;
    }
    int v1 = validCurrentWindow() ? windows[currentWindow].field_38 : 0;
    if (region->mouseEventCallback != NULL) {
        region->mouseEventCallback(region, region->mouseEventCallbackUserData, a2);
        if (!validCurrentWindow() || v1 != windows[currentWindow].field_38) {
            return;
        }
    }
    // NOTE: was rightProcs[] here, so left-button region procs never ran
    // and right-button procs ran for left events.
    if (region->program != NULL && region->procs[a2] != 0) {
        executeProc(region->program, region->procs[a2]);
    }
}

// 0x4A3910
bool windowActivateRegion(const char* regionName, int a2)
{
    if (!validCurrentWindow() || regionName == NULL || a2 < 0 || a2 > 8) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->regions == NULL) {
        return false;
    }
    for (int index = 0; index < managedWindow->regionsLength; index++) {
        Region* region = managedWindow->regions[index];
        if (region != NULL && compat_stricmp(regionGetName(region), regionName) == 0) {
            if (a2 <= 4) {
                doRegionFunc(region, a2);
            } else {
                doRegionRightFunc(region, a2 - 5);
            }
            return true;
        }
    }
    return false;
}

// 0x4A39F8
int getInput()
{
    // 0x508764
    static int said_quit = 1;

    int keyCode = get_input();
    if (keyCode == KEY_CTRL_Q || keyCode == KEY_CTRL_X || keyCode == KEY_F10) {
        game_quit_with_confirm();
    }

    if (game_user_wants_to_quit != 0) {
        said_quit = 1 - said_quit;
        if (said_quit) {
            return -1;
        }

        return KEY_ESCAPE;
    }

    for (int index = 0; inputFunc != NULL && index < numInputFunc; index++) {
        WindowInputHandler* handler = inputFunc[index];
        if (handler != NULL) {
            if (handler(keyCode) != 0) {
                return -1;
            }
        }
    }

    return keyCode;
}

// 0x4A3A88
static void doButtonOn(int btn, int keyCode)
{
    doButtonProc(btn, MANAGED_BUTTON_MOUSE_EVENT_ENTER);
}

// 0x4A3A90
static void doButtonProc(int btn, int mouseEvent)
{
    if (mouseEvent < 0 || mouseEvent >= MANAGED_BUTTON_MOUSE_EVENT_COUNT) {
        return;
    }
    int win = win_last_button_winID();
    if (win == -1) {
        return;
    }

    for (int windowIndex = 0; windowIndex < MANAGED_WINDOW_COUNT; windowIndex++) {
        ManagedWindow* managedWindow = &(windows[windowIndex]);
        if (managedWindow->window == win && managedWindow->buttons != NULL) {
            for (int buttonIndex = 0; buttonIndex < managedWindow->buttonsLength; buttonIndex++) {
                ManagedButton* managedButton = &(managedWindow->buttons[buttonIndex]);
                if (managedButton->btn == btn) {
                    if ((managedButton->flags & 0x02) != 0) {
                        win_set_button_rest_state(managedButton->btn, 0, 0);
                    } else {
                        if (managedButton->program != NULL && managedButton->procs[mouseEvent] != 0) {
                            executeProc(managedButton->program, managedButton->procs[mouseEvent]);
                        }

                        if (managedButton->mouseEventCallback != NULL) {
                            managedButton->mouseEventCallback(managedButton->mouseEventCallbackUserData, mouseEvent);
                        }
                    }
                }
            }
        }
    }
}

// 0x4A3B50
static void doButtonOff(int btn, int keyCode)
{
    doButtonProc(btn, MANAGED_BUTTON_MOUSE_EVENT_EXIT);
}

// 0x4A3B5C
static void doButtonPress(int btn, int keyCode)
{
    doButtonProc(btn, MANAGED_BUTTON_MOUSE_EVENT_BUTTON_DOWN);
}

// 0x4A3B64
static void doButtonRelease(int btn, int keyCode)
{
    doButtonProc(btn, MANAGED_BUTTON_MOUSE_EVENT_BUTTON_UP);
}

// 0x4A3B70
static void doRightButtonPress(int btn, int keyCode)
{
    doRightButtonProc(btn, MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_DOWN);
}

// 0x4A3B74
static void doRightButtonProc(int btn, int mouseEvent)
{
    if (mouseEvent < 0 || mouseEvent >= MANAGED_BUTTON_RIGHT_MOUSE_EVENT_COUNT) {
        return;
    }
    int win = win_last_button_winID();
    if (win == -1) {
        return;
    }

    for (int windowIndex = 0; windowIndex < MANAGED_WINDOW_COUNT; windowIndex++) {
        ManagedWindow* managedWindow = &(windows[windowIndex]);
        if (managedWindow->window == win && managedWindow->buttons != NULL) {
            for (int buttonIndex = 0; buttonIndex < managedWindow->buttonsLength; buttonIndex++) {
                ManagedButton* managedButton = &(managedWindow->buttons[buttonIndex]);
                if (managedButton->btn == btn) {
                    if ((managedButton->flags & 0x02) != 0) {
                        win_set_button_rest_state(managedButton->btn, 0, 0);
                    } else {
                        if (managedButton->program != NULL && managedButton->rightProcs[mouseEvent] != 0) {
                            executeProc(managedButton->program, managedButton->rightProcs[mouseEvent]);
                        }

                        if (managedButton->rightMouseEventCallback != NULL) {
                            managedButton->rightMouseEventCallback(managedButton->rightMouseEventCallbackUserData, mouseEvent);
                        }
                    }
                }
            }
        }
    }
}

// 0x4A3C34
static void doRightButtonRelease(int btn, int keyCode)
{
    doRightButtonProc(btn, MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_UP);
}

// 0x4A3C40
static void setButtonGFX(int width, int height, unsigned char* normal, unsigned char* pressed, unsigned char* a5)
{
    if (width <= 0 || height <= 0) {
        return;
    }
    if (width < 4 || height < 4) {
        if (normal != NULL) buf_fill(normal, width, height, width, colorTable[0]);
        if (pressed != NULL) buf_fill(pressed, width, height, width, colorTable[0]);
        if (a5 != NULL) buf_fill(a5, width, height, width, colorTable[0]);
        return;
    }
    if (normal != NULL) {
        buf_fill(normal, width, height, width, colorTable[0]);
        buf_fill(normal + width + 1, width - 2, height - 2, width, intensityColorTable[colorTable[32767]][89]);
        draw_line(normal, width, 1, 1, width - 2, 1, colorTable[32767]);
        draw_line(normal, width, 2, 2, width - 3, 2, colorTable[32767]);
        draw_line(normal, width, 1, height - 2, width - 2, height - 2, intensityColorTable[colorTable[32767]][44]);
        draw_line(normal, width, 2, height - 3, width - 3, height - 3, intensityColorTable[colorTable[32767]][44]);
        draw_line(normal, width, width - 2, 1, width - 3, 2, intensityColorTable[colorTable[32767]][89]);
        draw_line(normal, width, 1, 2, 1, height - 3, colorTable[32767]);
        draw_line(normal, width, 2, 3, 2, height - 4, colorTable[32767]);
        draw_line(normal, width, width - 2, 2, width - 2, height - 3, intensityColorTable[colorTable[32767]][44]);
        draw_line(normal, width, width - 3, 3, width - 3, height - 4, intensityColorTable[colorTable[32767]][44]);
        draw_line(normal, width, 1, height - 2, 2, height - 3, intensityColorTable[colorTable[32767]][89]);
    }

    if (pressed != NULL) {
        buf_fill(pressed, width, height, width, colorTable[0]);
        buf_fill(pressed + width + 1, width - 2, height - 2, width, intensityColorTable[colorTable[32767]][89]);
        draw_line(pressed, width, 1, 1, width - 2, 1, colorTable[32767] + 44);
        draw_line(pressed, width, 1, 1, 1, height - 2, colorTable[32767] + 44);
    }

    if (a5 != NULL) {
        buf_fill(a5, width, height, width, colorTable[0]);
        buf_fill(a5 + width + 1, width - 2, height - 2, width, intensityColorTable[colorTable[32767]][89]);
        draw_line(a5, width, 1, 1, width - 2, 1, colorTable[32767]);
        draw_line(a5, width, 2, 2, width - 3, 2, colorTable[32767]);
        draw_line(a5, width, 1, height - 2, width - 2, height - 2, intensityColorTable[colorTable[32767]][44]);
        draw_line(a5, width, 2, height - 3, width - 3, height - 3, intensityColorTable[colorTable[32767]][44]);
        draw_line(a5, width, width - 2, 1, width - 3, 2, intensityColorTable[colorTable[32767]][89]);
        draw_line(a5, width, 1, 2, 1, height - 3, colorTable[32767]);
        draw_line(a5, width, 2, 3, 2, height - 4, colorTable[32767]);
        draw_line(a5, width, width - 2, 2, width - 2, height - 3, intensityColorTable[colorTable[32767]][44]);
        draw_line(a5, width, width - 3, 3, width - 3, height - 4, intensityColorTable[colorTable[32767]][44]);
        draw_line(a5, width, 1, height - 2, 2, height - 3, intensityColorTable[colorTable[32767]][89]);
    }
}

// 0x4A411C
static void redrawButton(ManagedButton* button)
{
    if (button != NULL) {
        win_register_button_image(button->btn, button->normal, button->pressed, button->hover, 0);
    }
}

// 0x4A4138
int windowHide()
{
    if (!validCurrentWindow()) return 0;
    win_hide(windows[currentWindow].window);
    return 1;
}

// 0x4A4170
int windowShow()
{
    if (!validCurrentWindow()) return 0;
    win_show(windows[currentWindow].window);
    return 1;
}

// 0x4A41A8
int windowDraw()
{
    if (!validCurrentWindow()) return 0;
    win_draw(windows[currentWindow].window);
    return 1;
}

// 0x4A41E0
int windowDrawRect(int left, int top, int right, int bottom)
{
    if (!validCurrentWindow()) return 0;
    Rect rect;
    rect.ulx = left < 0 ? 0 : left;
    rect.uly = top < 0 ? 0 : top;
    rect.lrx = right >= windows[currentWindow].width ? windows[currentWindow].width - 1 : right;
    rect.lry = bottom >= windows[currentWindow].height ? windows[currentWindow].height - 1 : bottom;
    if (rect.lrx < rect.ulx || rect.lry < rect.uly) return 0;
    win_draw_rect(windows[currentWindow].window, &rect);
    return 1;
}

// 0x4A4220
int windowDrawRectID(int windowId, int left, int top, int right, int bottom)
{
    if (windowId < 0 || windowId >= MANAGED_WINDOW_COUNT || windows[windowId].window == -1) return 0;
    Rect rect;
    rect.ulx = left < 0 ? 0 : left;
    rect.uly = top < 0 ? 0 : top;
    rect.lrx = right >= windows[windowId].width ? windows[windowId].width - 1 : right;
    rect.lry = bottom >= windows[windowId].height ? windows[windowId].height - 1 : bottom;
    if (rect.lrx < rect.ulx || rect.lry < rect.uly) return 0;
    win_draw_rect(windows[windowId].window, &rect);
    return 1;
}

// 0x4A425C
int windowWidth()
{
    return validCurrentWindow() ? windows[currentWindow].width : 0;
}

// 0x4A427C
int windowHeight()
{
    return validCurrentWindow() ? windows[currentWindow].height : 0;
}

// 0x4A429C
int windowSX()
{
    if (!validCurrentWindow()) return 0;
    Rect rect = { 0, 0, 0, 0 };
    win_get_rect(windows[currentWindow].window, &rect);
    return rect.ulx;
}

// 0x4A42CC
int windowSY()
{
    if (!validCurrentWindow()) return 0;
    Rect rect = { 0, 0, 0, 0 };
    win_get_rect(windows[currentWindow].window, &rect);
    return rect.uly;
}

// 0x4A42FC
int pointInWindow(int x, int y)
{
    if (!validCurrentWindow()) return 0;
    Rect rect = { 0, 0, 0, 0 };
    win_get_rect(windows[currentWindow].window, &rect);
    return x >= rect.ulx && x <= rect.lrx && y >= rect.uly && y <= rect.lry;
}

// 0x4A4350
int windowGetRect(Rect* rect)
{
    if (!validCurrentWindow() || rect == NULL) return -1;
    return win_get_rect(windows[currentWindow].window, rect);
}

// 0x4A437C
int windowGetID()
{
    return currentWindow;
}

// 0x4A4384
int windowGetGNWID()
{
    return validCurrentWindow() ? windows[currentWindow].window : -1;
}

// 0x4A43A4
int windowGetSpecificGNWID(int windowIndex)
{
    if (windowIndex >= 0 && windowIndex < MANAGED_WINDOW_COUNT) {
        return windows[windowIndex].window;
    }

    return -1;
}

// 0x4A43CC
bool deleteWindow(const char* windowName)
{
    if (windowName == NULL) return false;
    int index;
    for (index = 0; index < MANAGED_WINDOW_COUNT; index++) {
        ManagedWindow* managedWindow = &(windows[index]);
        // Only live windows match: a deleted slot keeps no name, so a
        // second delete of the same (or empty) name cannot double-free.
        if (managedWindow->window != -1 && compat_stricmp(managedWindow->name, windowName) == 0) {
            break;
        }
    }
    if (index == MANAGED_WINDOW_COUNT) return false;
    if (deleteWindowFunc != NULL) {
        deleteWindowFunc(index, windowName);
    }
    ManagedWindow* managedWindow = &(windows[index]);
    win_delete_widgets(managedWindow->window);
    win_delete(managedWindow->window);
    managedWindow->window = -1;
    managedWindow->name[0] = '\0';
    managedWindow->width = 0;
    managedWindow->height = 0;
    managedWindow->currentRegionIndex = -1;
    if (currentWindow == index) {
        currentWindow = -1;
    }
    if (managedWindow->buttons != NULL) {
        for (int i = 0; i < managedWindow->buttonsLength; i++) {
            ManagedButton* button = &(managedWindow->buttons[i]);
            myfree(button->hover, __FILE__, __LINE__);
            myfree(button->field_4C, __FILE__, __LINE__);
            myfree(button->pressed, __FILE__, __LINE__);
            myfree(button->normal, __FILE__, __LINE__);
            myfree(button->field_50, __FILE__, __LINE__);
        }
        myfree(managedWindow->buttons, __FILE__, __LINE__);
        managedWindow->buttons = NULL;
    }
    managedWindow->buttonsLength = 0;
    if (managedWindow->regions != NULL) {
        for (int i = 0; i < managedWindow->regionsLength; i++) {
            if (managedWindow->regions[i] != NULL) {
                regionDelete(managedWindow->regions[i]);
            }
        }
        myfree(managedWindow->regions, __FILE__, __LINE__);
        managedWindow->regions = NULL;
    }
    managedWindow->regionsLength = 0;
    return true;
}

// 0x4A45EC
int resizeWindow(const char* windowName, int x, int y, int width, int height)
{
    // TODO: Incomplete.
    return -1;
}

// 0x4A49A4
int scaleWindow(const char* windowName, int x, int y, int width, int height)
{
    // TODO: Incomplete.
    return -1;
}

// 0x4A4A5C
int createWindow(const char* windowName, int x, int y, int width, int height, int a6, int flags)
{
    if (windowName == NULL || windowName[0] == '\0'
        || width <= 0 || height <= 0 || width > 8192 || height > 8192
        || (long long)width * height > 64LL * 1024 * 1024
        || x < -8192 || x > 8192 || y < -8192 || y > 8192) {
        return -1;
    }
    int windowIndex = -1;
    for (int index = 0; index < MANAGED_WINDOW_COUNT; index++) {
        ManagedWindow* managedWindow = &(windows[index]);
        if (managedWindow->window == -1) {
            windowIndex = index;
            break;
        } else if (compat_stricmp(managedWindow->name, windowName) == 0) {
            deleteWindow(windowName);
            windowIndex = index;
            break;
        }
    }
    if (windowIndex == -1) return -1;
    ManagedWindow* managedWindow = &(windows[windowIndex]);
    memset(managedWindow, 0, sizeof(*managedWindow));
    managedWindow->window = -1;
    strncpy(managedWindow->name, windowName, sizeof(managedWindow->name) - 1);
    managedWindow->name[sizeof(managedWindow->name) - 1] = '\0';
    managedWindow->field_54 = 1.0;
    managedWindow->field_58 = 1.0;
    managedWindow->currentRegionIndex = -1;
    managedWindow->width = width;
    managedWindow->height = height;
    flags |= 0x101;
    if (createWindowFunc != NULL) {
        createWindowFunc(windowIndex, managedWindow->name, &flags);
    }
    managedWindow->window = win_add(x, y, width, height, a6, flags);
    if (managedWindow->window == -1) {
        managedWindow->name[0] = '\0';
        managedWindow->width = 0;
        managedWindow->height = 0;
        return -1;
    }
    managedWindow->field_4C = a6;
    managedWindow->field_50 = flags;
    return windowIndex;
}

// 0x4A4BC4
int windowOutput(char* string)
{
    if (!validCurrentWindow() || string == NULL) {
        return 0;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);

    int x = (int)(managedWindow->field_44 * managedWindow->field_54);
    int y = (int)(managedWindow->field_48 * managedWindow->field_58);
    // NOTE: Uses `add` at 0x4B810E, not bitwise `or`.
    int flags = windowGetTextColor() + windowGetTextFlags();
    win_print(managedWindow->window, string, 0, x, y, flags);

    return 1;
}

// 0x4A4C68
bool windowGotoXY(int x, int y)
{
    if (!validCurrentWindow()) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    long long sx = (long long)(x * managedWindow->field_54);
    long long sy = (long long)(y * managedWindow->field_58);
    managedWindow->field_44 = sx < 0 ? 0 : (sx > managedWindow->width ? managedWindow->width : (int)sx);
    managedWindow->field_48 = sy < 0 ? 0 : (sy > managedWindow->height ? managedWindow->height : (int)sy);

    return true;
}

// 0x4A4CD8
bool selectWindowID(int index)
{
    if (index < 0 || index >= MANAGED_WINDOW_COUNT) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[index]);
    if (managedWindow->window == -1) {
        return false;
    }

    currentWindow = index;

    if (selectWindowFunc != NULL) {
        selectWindowFunc(index, managedWindow->name);
    }

    return true;
}

// 0x4A4D30
int selectWindow(const char* windowName)
{
    if (windowName == NULL) {
        return -1;
    }
    if (validCurrentWindow()) {
        ManagedWindow* managedWindow = &(windows[currentWindow]);
        if (compat_stricmp(managedWindow->name, windowName) == 0) {
            return currentWindow;
        }
    }

    int index;
    for (index = 0; index < MANAGED_WINDOW_COUNT; index++) {
        ManagedWindow* managedWindow = &(windows[index]);
        if (managedWindow->window != -1) {
            if (compat_stricmp(managedWindow->name, windowName) == 0) {
                break;
            }
        }
    }

    if (selectWindowID(index)) {
        return index;
    }

    return -1;
}

// 0x4A4DB4
int windowGetDefined(const char* name)
{
    if (name == NULL) return 0;
    int index;

    for (index = 0; index < MANAGED_WINDOW_COUNT; index++) {
        if (windows[index].window != -1 && compat_stricmp(windows[index].name, name) == 0) {
            return 1;
        }
    }

    return 0;
}

// 0x4A4DF0
unsigned char* windowGetBuffer()
{
    if (validCurrentWindow()) {
        ManagedWindow* managedWindow = &(windows[currentWindow]);
        return win_get_buf(managedWindow->window);
    }

    return NULL;
}

// 0x4A4E1C
char* windowGetName()
{
    if (validCurrentWindow()) {
        return windows[currentWindow].name;
    }

    return NULL;
}

// 0x4A4E44
int pushWindow(const char* windowName)
{
    if (windowName == NULL || winTOS >= MANAGED_WINDOW_COUNT - 1) {
        return -1;
    }
    int oldCurrentWindowIndex = currentWindow;
    int windowIndex = selectWindow(windowName);
    if (windowIndex == -1) {
        return -1;
    }
    for (int index = 0; index <= winTOS; index++) {
        if (winStack[index] == oldCurrentWindowIndex) {
            memmove(&(winStack[index]), &(winStack[index + 1]),
                sizeof(*winStack) * (winTOS - index));
            winTOS--;
            break;
        }
    }
    winTOS++;
    winStack[winTOS] = oldCurrentWindowIndex;
    return windowIndex;
}

// 0x4A4EE8
int popWindow()
{
    if (winTOS < 0 || winTOS >= MANAGED_WINDOW_COUNT) {
        winTOS = -1;
        return -1;
    }
    int windowIndex = winStack[winTOS];
    winTOS--;
    if (windowIndex < 0 || windowIndex >= MANAGED_WINDOW_COUNT
        || windows[windowIndex].window == -1) {
        return -1;
    }
    return selectWindow(windows[windowIndex].name);
}

// 0x4A4F28
void windowPrintBuf(int win, char* string, int stringLength, int width, int maxY, int x, int y, int flags, int textAlignment)
{
    if (string == NULL || stringLength <= 0 || width <= 0) {
        return;
    }
    unsigned char* windowBuffer = win_get_buf(win);
    int windowWidthPx = win_width(win);
    int windowHeightPx = win_height(win);
    if (windowBuffer == NULL || windowWidthPx <= 0 || windowHeightPx <= 0) {
        return;
    }
    if (maxY > windowHeightPx) maxY = windowHeightPx;
    if (y >= maxY || y >= windowHeightPx) {
        return;
    }
    int actualLength = (int)strlen(string);
    if (stringLength > actualLength) stringLength = actualLength;
    if (stringLength > 255) stringLength = 255;
    if (stringLength <= 0) return;
    char* stringCopy = (char*)mymalloc(stringLength + 1, __FILE__, __LINE__);
    memcpy(stringCopy, string, stringLength);
    stringCopy[stringLength] = '\0';
    int stringWidth = text_width(stringCopy);
    int stringHeight = text_height();
    if (stringWidth <= 0 || stringHeight <= 0 || stringWidth > 16384 || stringHeight > 4096) {
        myfree(stringCopy, __FILE__, __LINE__);
        return;
    }
    if ((flags & FONT_SHADOW) != 0) {
        stringWidth++;
        stringHeight++;
    }
    unsigned char* backgroundBuffer = (unsigned char*)mycalloc(stringWidth, stringHeight, __FILE__, __LINE__);
    text_to_buf(backgroundBuffer, stringCopy, stringWidth, stringWidth, flags);
    int srcX = 0;
    int blitWidth = width;
    switch (textAlignment) {
    case TEXT_ALIGNMENT_RIGHT:
        if (stringWidth <= width) { x += (width - stringWidth); blitWidth = stringWidth; }
        else srcX = stringWidth - width;
        break;
    case TEXT_ALIGNMENT_CENTER:
        if (stringWidth <= width) { x += (width - stringWidth) / 2; blitWidth = stringWidth; }
        else srcX = (stringWidth - width) / 2;
        break;
    default:
        if (stringWidth < width) blitWidth = stringWidth;
        break;
    }
    int blitHeight = stringHeight;
    int srcY = 0;
    // Clip destination rectangle to the window (and maxY).
    if (x < 0) { srcX += -x; blitWidth += x; x = 0; }
    if (y < 0) { srcY += -y; blitHeight += y; y = 0; }
    if (x + blitWidth > windowWidthPx) blitWidth = windowWidthPx - x;
    if (y + blitHeight > maxY) blitHeight = maxY - y;
    if (srcX + blitWidth > stringWidth) blitWidth = stringWidth - srcX;
    if (srcY + blitHeight > stringHeight) blitHeight = stringHeight - srcY;
    if (blitWidth > 0 && blitHeight > 0 && srcX >= 0 && srcY >= 0) {
        unsigned char* src = backgroundBuffer + srcY * stringWidth + srcX;
        unsigned char* dest = windowBuffer + windowWidthPx * y + x;
        if ((flags & 0x2000000) != 0) {
            trans_buf_to_buf(src, blitWidth, blitHeight, stringWidth, dest, windowWidthPx);
        } else {
            buf_to_buf(src, blitWidth, blitHeight, stringWidth, dest, windowWidthPx);
        }
    }
    myfree(backgroundBuffer, __FILE__, __LINE__);
    myfree(stringCopy, __FILE__, __LINE__);
}

// 0x4A514C
char** windowWordWrap(char* string, int maxLength, int a3, int* substringListLengthPtr)
{
    if (substringListLengthPtr == NULL) {
        return NULL;
    }
    *substringListLengthPtr = 0;
    if (string == NULL || string[0] == '\0') {
        return NULL;
    }
    if (maxLength <= 0) {
        maxLength = 1;
    }
    char** substringList = NULL;
    int substringListLength = 0;
    const char* start = string;
    while (*start != '\0') {
        // Find the longest prefix fitting maxLength (a3 = initial indent
        // width on the first line), stopping at a newline.
        int widthSoFar = (substringListLength == 0 && a3 > 0) ? a3 : 0;
        const char* pch = start;
        const char* lastSpace = NULL;
        while (*pch != '\0' && *pch != '\n') {
            int charWidth = text_char_width(*pch & 0xFF) + text_spacing();
            if (widthSoFar + charWidth > maxLength && pch != start) {
                break;
            }
            widthSoFar += charWidth;
            if (*pch == ' ') {
                lastSpace = pch;
            }
            pch++;
            if (widthSoFar > maxLength) {
                break; // single char wider than line: emit it alone
            }
        }
        const char* lineEnd;
        const char* next;
        if (*pch == '\n') {
            lineEnd = pch;
            next = pch + 1;
        } else if (*pch == '\0') {
            lineEnd = pch;
            next = pch;
        } else if (lastSpace != NULL && lastSpace != start) {
            lineEnd = lastSpace;
            next = lastSpace + 1;
            while (*next == ' ') next++;
        } else {
            // Long word / tiny width: hard-split, always progressing.
            lineEnd = pch;
            next = pch;
        }
        if (lineEnd == start && *next == '\0' && *start == '\n') {
            // trailing newline: no extra empty line
            break;
        }
        substringList = (char**)myrealloc(substringList,
            sizeof(*substringList) * (substringListLength + 1), __FILE__, __LINE__);
        char* substring = (char*)mymalloc(lineEnd - start + 1, __FILE__, __LINE__);
        memcpy(substring, start, lineEnd - start);
        substring[lineEnd - start] = '\0';
        substringList[substringListLength++] = substring;
        start = next;
        if (substringListLength > 100000) break;
    }
    *substringListLengthPtr = substringListLength;
    return substringList;
}

// 0x4A5320
void windowFreeWordList(char** substringList, int substringListLength)
{
    if (substringList == NULL) {
        return;
    }

    if (substringListLength < 0) substringListLength = 0;
    for (int index = 0; index < substringListLength; index++) {
        myfree(substringList[index], __FILE__, __LINE__);
    }

    myfree(substringList, __FILE__, __LINE__); // "..\int\WINDOW.C", 1201
}

// Renders multiline string in the specified bounding box.
//
// 0x4A5368
void windowWrapLineWithSpacing(int win, char* string, int width, int height, int x, int y, int flags, int textAlignment, int a9)
{
    if (string == NULL || width <= 0 || height <= 0) {
        return;
    }
    if (a9 < 0) a9 = 0;
    if (a9 > 4096) a9 = 4096;
    int substringListLength;
    char** substringList = windowWordWrap(string, width, 0, &substringListLength);

    for (int index = 0; index < substringListLength; index++) {
        long long v1ll = (long long)y + (long long)index * (a9 + text_height());
        if (v1ll > height + y) break;
        int v1 = (int)v1ll;
        windowPrintBuf(win, substringList[index], strlen(substringList[index]), width, height + y, x, v1, flags, textAlignment);
    }

    windowFreeWordList(substringList, substringListLength);
}

// Renders multiline string in the specified bounding box.
//
// 0x4A5410
void windowWrapLine(int win, char* string, int width, int height, int x, int y, int flags, int textAlignment)
{
    windowWrapLineWithSpacing(win, string, width, height, x, y, flags, textAlignment, 0);
}

// 0x4A5434
bool windowPrintRect(char* string, int a2, int textAlignment)
{
    if (!validCurrentWindow() || string == NULL || a2 <= 0) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    int width = (int)(a2 * managedWindow->field_54);
    int height = win_height(managedWindow->window);
    int x = managedWindow->field_44;
    int y = managedWindow->field_48;
    int flags = windowGetTextColor() | 0x2000000;

    // NOTE: Uninline.
    windowWrapLine(managedWindow->window, string, width, height, x, y, flags, textAlignment);

    return true;
}

// 0x4A54C4
bool windowFormatMessage(char* string, int x, int y, int width, int height, int textAlignment)
{
    if (!validCurrentWindow() || string == NULL) return false;
    int flags = windowGetTextColor() | 0x2000000;
    windowWrapLine(windows[currentWindow].window, string, width, height, x, y, flags, textAlignment);
    return true;
}

// 0x4A5528
int windowFormatMessageColor(char* string, int x, int y, int width, int height, int textAlignment, int flags)
{
    if (!validCurrentWindow() || string == NULL) return 0;
    windowWrapLine(windows[currentWindow].window, string, width, height, x, y, flags, textAlignment);
    return 1;
}

// 0x4A5574
bool windowPrint(char* string, int a2, int x, int y, int a5)
{
    if (!validCurrentWindow() || string == NULL) return false;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    long long sx = (long long)(x * managedWindow->field_54);
    long long sy = (long long)(y * managedWindow->field_58);
    if (sx < -8192 || sx > 8192 || sy < -8192 || sy > 8192) return false;
    win_print(managedWindow->window, string, a2, (int)sx, (int)sy, a5);
    return true;
}

// 0x4A55EC
int windowPrintFont(char* string, int a2, int x, int y, int a5, int font)
{
    int oldFont;

    oldFont = text_curr();
    text_font(font);

    windowPrint(string, a2, x, y, a5);

    text_font(oldFont);

    return 1;
}

// 0x4A5620
void displayInWindow(unsigned char* data, int width, int height, int pitch)
{
    if (data == NULL || width <= 0 || height <= 0 || pitch < width
        || width > 16384 || height > 16384 || !validCurrentWindow()) {
        return;
    }
    if (displayFunc != NULL) {
        displayFunc(currentWindow, windows[currentWindow].name, data, width, height);
    }
    unsigned char* windowBuffer = windowGetBuffer();
    if (windowBuffer == NULL) {
        return;
    }
    if (width == pitch && pitch == windowWidth() && height == windowHeight()) {
        memcpy(windowBuffer, data, (size_t)width * (size_t)height);
    } else {
        drawScaled(windowBuffer, windowWidth(), windowHeight(), windowWidth(),
            data, width, height, pitch);
    }
}

// 0x4A5778
void displayFile(char* fileName)
{
    int width;
    int height;
    unsigned char* data = loadDataFile(fileName, &width, &height);
    if (data != NULL) {
        displayInWindow(data, width, height, width);
        myfree(data, __FILE__, __LINE__); // "..\int\WINDOW.C", 1294
    }
}

// 0x4A57B8
void displayFileRaw(char* fileName)
{
    int width;
    int height;
    unsigned char* data = loadRawDataFile(fileName, &width, &height);
    if (data != NULL) {
        displayInWindow(data, width, height, width);
        myfree(data, __FILE__, __LINE__); // "..\int\WINDOW.C", 1305
    }
}

// 0x4A5918
int windowDisplayRaw(char* fileName)
{
    int imageWidth;
    int imageHeight;
    unsigned char* imageData;

    imageData = loadDataFile(fileName, &imageWidth, &imageHeight);
    if (imageData == NULL) {
        return 0;
    }

    displayInWindow(imageData, imageWidth, imageHeight, imageWidth);

    myfree(imageData, __FILE__, __LINE__); // "..\int\WINDOW.C", 1363

    return 1;
}

// 0x4A595C
bool windowDisplay(char* fileName, int x, int y, int width, int height)
{
    int imageWidth;
    int imageHeight;
    unsigned char* imageData = loadDataFile(fileName, &imageWidth, &imageHeight);
    if (imageData == NULL) {
        return false;
    }

    windowDisplayBuf(imageData, imageWidth, imageHeight, x, y, width, height);

    myfree(imageData, __FILE__, __LINE__); // "..\int\WINDOW.C", 1376

    return true;
}

// 0x4A59AC
int windowDisplayScaled(char* fileName, int x, int y, int width, int height)
{
    int imageWidth;
    int imageHeight;
    unsigned char* imageData;

    imageData = loadDataFile(fileName, &imageWidth, &imageHeight);
    if (imageData == NULL) {
        return 0;
    }

    windowDisplayBufScaled(imageData, imageWidth, imageHeight, x, y, width, height);

    myfree(imageData, __FILE__, __LINE__); // "..\int\WINDOW.C", 1389

    return 1;
}

// 0x4A59FC
static bool clipDisplayRect(int srcWidth, int srcHeight, int* destX, int* destY,
    int* destWidth, int* destHeight, int* srcX, int* srcY)
{
    if (!validCurrentWindow()) return false;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    *srcX = 0;
    *srcY = 0;
    if (*destWidth > srcWidth) *destWidth = srcWidth;
    if (*destHeight > srcHeight) *destHeight = srcHeight;
    if (*destX < 0) { *srcX = -*destX; *destWidth += *destX; *destX = 0; }
    if (*destY < 0) { *srcY = -*destY; *destHeight += *destY; *destY = 0; }
    if (*destX + *destWidth > managedWindow->width) *destWidth = managedWindow->width - *destX;
    if (*destY + *destHeight > managedWindow->height) *destHeight = managedWindow->height - *destY;
    if (*srcX + *destWidth > srcWidth) *destWidth = srcWidth - *srcX;
    if (*srcY + *destHeight > srcHeight) *destHeight = srcHeight - *srcY;
    return *destWidth > 0 && *destHeight > 0;
}

bool windowDisplayBuf(unsigned char* src, int srcWidth, int srcHeight, int destX, int destY, int destWidth, int destHeight)
{
    if (src == NULL || srcWidth <= 0 || srcHeight <= 0) return false;
    int srcX, srcY;
    if (!clipDisplayRect(srcWidth, srcHeight, &destX, &destY, &destWidth, &destHeight, &srcX, &srcY)) return false;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    unsigned char* windowBuffer = win_get_buf(managedWindow->window);
    if (windowBuffer == NULL) return false;
    buf_to_buf(src + srcY * srcWidth + srcX, destWidth, destHeight, srcWidth,
        windowBuffer + managedWindow->width * destY + destX, managedWindow->width);
    return true;
}

// 0x4A5A70
int windowDisplayTransBuf(unsigned char* src, int srcWidth, int srcHeight, int destX, int destY, int destWidth, int destHeight)
{
    if (src == NULL || srcWidth <= 0 || srcHeight <= 0) return 0;
    int srcX, srcY;
    if (!clipDisplayRect(srcWidth, srcHeight, &destX, &destY, &destWidth, &destHeight, &srcX, &srcY)) return 0;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    unsigned char* windowBuffer = win_get_buf(managedWindow->window);
    if (windowBuffer == NULL) return 0;
    trans_buf_to_buf(src + srcY * srcWidth + srcX, destWidth, destHeight, srcWidth,
        windowBuffer + destY * managedWindow->width + destX, managedWindow->width);
    return 1;
}

// 0x4A5AE4
int windowDisplayBufScaled(unsigned char* src, int srcWidth, int srcHeight, int destX, int destY, int destWidth, int destHeight)
{
    if (src == NULL || srcWidth <= 0 || srcHeight <= 0 || destWidth <= 0 || destHeight <= 0
        || !validCurrentWindow()) {
        return 0;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    // Clip destination to window; scaling is over the clipped rect (a
    // partially off-screen scaled image squashes rather than crops,
    // which is safe and only affects already-broken placements).
    if (destX < 0) { destWidth += destX; destX = 0; }
    if (destY < 0) { destHeight += destY; destY = 0; }
    if (destX + destWidth > managedWindow->width) destWidth = managedWindow->width - destX;
    if (destY + destHeight > managedWindow->height) destHeight = managedWindow->height - destY;
    if (destWidth <= 0 || destHeight <= 0) return 0;
    unsigned char* windowBuffer = win_get_buf(managedWindow->window);
    if (windowBuffer == NULL) return 0;
    drawScaled(windowBuffer + destY * managedWindow->width + destX,
        destWidth, destHeight, managedWindow->width, src, srcWidth, srcHeight, srcWidth);
    return 1;
}

// 0x4A5B54
int windowGetXres()
{
    return xres;
}

// 0x4A5B5C
int windowGetYres()
{
    return yres;
}

// 0x4A5B64
static void windowRemoveProgramReferences(Program* program)
{
    for (int index = 0; index < MANAGED_WINDOW_COUNT; index++) {
        ManagedWindow* managedWindow = &(windows[index]);
        if (managedWindow->window != -1 && managedWindow->buttons != NULL) {
            for (int index = 0; index < managedWindow->buttonsLength; index++) {
                ManagedButton* managedButton = &(managedWindow->buttons[index]);
                if (program == managedButton->program) {
                    managedButton->program = NULL;
                    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_ENTER] = 0;
                    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_EXIT] = 0;
                    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_BUTTON_DOWN] = 0;
                    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_BUTTON_UP] = 0;
                    managedButton->rightProcs[0] = 0;
                    managedButton->rightProcs[1] = 0;
                }
            }
        }
        if (managedWindow->window != -1 && managedWindow->regions != NULL) {
            for (int index = 0; index < managedWindow->regionsLength; index++) {
                Region* region = managedWindow->regions[index];
                if (region != NULL) {
                    if (program == region->program) {
                        region->program = NULL;
                        region->procs[1] = 0;
                        region->procs[0] = 0;
                        region->procs[3] = 0;
                        region->procs[2] = 0;
                        region->rightProcs[0] = 0;
                        region->rightProcs[1] = 0;
                        region->rightProcs[2] = 0;
                        region->rightProcs[3] = 0;
                    }
                }
            }
        }
    }
}

// 0x4A5C9C
void initWindow(VideoOptions* video_options, int flags)
{
    char err[COMPAT_MAX_PATH];
    int rc;
    int i, j;

    interpretRegisterProgramDeleteCallback(windowRemoveProgramReferences);

    currentTextColorR = 0;
    currentTextColorG = 0;
    currentTextColorB = 0;
    currentHighlightColorR = 0;
    currentHighlightColorG = 0;
    currentHighlightColorB = 0;
    currentTextFlags = 0x2010000;

    // TODO: Review usage.
    yres = 640;
    xres = 480;

    for (int i = 0; i < MANAGED_WINDOW_COUNT; i++) {
        memset(&(windows[i]), 0, sizeof(windows[i]));
        windows[i].window = -1;
        windows[i].currentRegionIndex = -1;
    }
    currentWindow = -1;
    winTOS = -1;

    rc = win_init(video_options, flags);
    if (rc != WINDOW_MANAGER_OK) {
        switch (rc) {
        case WINDOW_MANAGER_ERR_INITIALIZING_VIDEO_MODE:
            snprintf(err, sizeof(err), "Error initializing video mode %dx%d\n", xres, yres);
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_NO_MEMORY:
            snprintf(err, sizeof(err), "Not enough memory to initialize video mode\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_INITIALIZING_TEXT_FONTS:
            snprintf(err, sizeof(err), "Couldn't find/load text fonts\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_WINDOW_SYSTEM_ALREADY_INITIALIZED:
            snprintf(err, sizeof(err), "Attempt to initialize window system twice\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_WINDOW_SYSTEM_NOT_INITIALIZED:
            snprintf(err, sizeof(err), "Window system not initialized\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_CURRENT_WINDOWS_TOO_BIG:
            snprintf(err, sizeof(err), "Current windows are too big for new resolution\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_INITIALIZING_DEFAULT_DATABASE:
            snprintf(err, sizeof(err), "Error initializing default database.\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_8:
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_ALREADY_RUNNING:
            snprintf(err, sizeof(err), "Program already running.\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_TITLE_NOT_SET:
            snprintf(err, sizeof(err), "Program title not set.\n");
            GNWSystemError(err);
            exit(1);
            break;
        case WINDOW_MANAGER_ERR_INITIALIZING_INPUT:
            snprintf(err, sizeof(err), "Failure initializing input devices.\n");
            GNWSystemError(err);
            exit(1);
            break;
        default:
            snprintf(err, sizeof(err), "Unknown error code %d\n", rc);
            GNWSystemError(err);
            exit(1);
            break;
        }
    }

    currentFont = 100;
    text_font(100);

    initMousemgr();

    mousemgrSetNameMangler(interpretMangleName);

    for (i = 0; i < 64; i++) {
        for (j = 0; j < 256; j++) {
            alphaBlendTable[(i << 8) + j] = ((i * j) >> 9);
        }
    }
}

// 0x4A5F60
void windowSetWindowFuncs(ManagedWindowCreateCallback* createCallback, ManagedWindowSelectFunc* selectCallback, WindowDeleteCallback* deleteCallback, DisplayInWindowCallback* displayCallback)
{
    if (createCallback != NULL) {
        createWindowFunc = createCallback;
    }

    if (selectCallback != NULL) {
        selectWindowFunc = selectCallback;
    }

    if (deleteCallback != NULL) {
        deleteWindowFunc = deleteCallback;
    }

    if (displayCallback != NULL) {
        displayFunc = displayCallback;
    }
}

// 0x4A5F88
void windowClose()
{
    for (int index = 0; index < MANAGED_WINDOW_COUNT; index++) {
        if (windows[index].window != -1) {
            char name[32];
            strncpy(name, windows[index].name, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
            deleteWindow(name);
        }
    }
    currentWindow = -1;
    winTOS = -1;
    if (inputFunc != NULL) {
        myfree(inputFunc, __FILE__, __LINE__);
        inputFunc = NULL;
    }
    numInputFunc = 0;
    mousemgrClose();
    db_exit();
    win_exit();
}

// Deletes button with the specified name or all buttons if it's NULL.
//
// 0x4A6054
bool windowDeleteButton(const char* buttonName)
{
    if (!validCurrentWindow()) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL || managedWindow->buttonsLength == 0) {
        return false;
    }

    if (buttonName == NULL) {
        for (int index = 0; index < managedWindow->buttonsLength; index++) {
            ManagedButton* managedButton = &(managedWindow->buttons[index]);
            win_delete_button(managedButton->btn);

            if (managedButton->hover != NULL) {
                myfree(managedButton->hover, __FILE__, __LINE__); // "..\int\WINDOW.C", 1654
                managedButton->hover = NULL;
            }

            if (managedButton->field_4C != NULL) {
                myfree(managedButton->field_4C, __FILE__, __LINE__); // "..\int\WINDOW.C", 1655
                managedButton->field_4C = NULL;
            }

            if (managedButton->pressed != NULL) {
                myfree(managedButton->pressed, __FILE__, __LINE__); // "..\int\WINDOW.C", 1656
                managedButton->pressed = NULL;
            }

            if (managedButton->normal != NULL) {
                myfree(managedButton->normal, __FILE__, __LINE__); // "..\int\WINDOW.C", 1657
                managedButton->normal = NULL;
            }

            if (managedButton->field_50 != NULL) {
                myfree(managedButton->field_50, __FILE__, __LINE__); // "..\int\WINDOW.C", 1658
                managedButton->field_50 = NULL;
            }
        }

        myfree(managedWindow->buttons, __FILE__, __LINE__); // "..\int\WINDOW.C", 1660
        managedWindow->buttons = NULL;
        managedWindow->buttonsLength = 0;

        return true;
    }

    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            win_delete_button(managedButton->btn);

            if (managedButton->hover != NULL) {
                myfree(managedButton->hover, __FILE__, __LINE__); // "..\int\WINDOW.C", 1671
                managedButton->hover = NULL;
            }

            if (managedButton->field_4C != NULL) {
                myfree(managedButton->field_4C, __FILE__, __LINE__); // "..\int\WINDOW.C", 1672
                managedButton->field_4C = NULL;
            }

            if (managedButton->pressed != NULL) {
                myfree(managedButton->pressed, __FILE__, __LINE__); // "..\int\WINDOW.C", 1673
                managedButton->pressed = NULL;
            }

            if (managedButton->normal != NULL) {
                myfree(managedButton->normal, __FILE__, __LINE__); // "..\int\WINDOW.C", 1674
                managedButton->normal = NULL;
            }

            if (managedButton->field_50 != NULL) {
                myfree(managedButton->field_50, __FILE__, __LINE__);
                managedButton->field_50 = NULL;
            }

            if (index != managedWindow->buttonsLength - 1) {
                // Move remaining buttons up. The last item is not reclaimed.
                memcpy(managedWindow->buttons + index, managedWindow->buttons + index + 1, sizeof(*(managedWindow->buttons)) * (managedWindow->buttonsLength - index - 1));
            }

            managedWindow->buttonsLength--;
            if (managedWindow->buttonsLength == 0) {
                myfree(managedWindow->buttons, __FILE__, __LINE__); // "..\int\WINDOW.C", 1678
                managedWindow->buttons = NULL;
            }

            return true;
        }
    }

    return false;
}

// 0x4A6304
void windowEnableButton(const char* buttonName, int enabled)
{
    if (!validCurrentWindow() || buttonName == NULL
        || windows[currentWindow].buttons == NULL) {
        return;
    }
    int index;

    for (index = 0; index < windows[currentWindow].buttonsLength; index++) {
        if (compat_stricmp(windows[currentWindow].buttons[index].name, buttonName) == 0) {
            if (enabled) {
                if (soundPressFunc != NULL || soundReleaseFunc != NULL) {
                    win_register_button_sound_func(windows[currentWindow].buttons[index].btn, soundPressFunc, soundReleaseFunc);
                }

                windows[currentWindow].buttons[index].flags &= ~0x02;
            } else {
                if (soundDisableFunc != NULL) {
                    win_register_button_sound_func(windows[currentWindow].buttons[index].btn, soundDisableFunc, NULL);
                }

                windows[currentWindow].buttons[index].flags |= 0x02;
            }
        }
    }
}

// 0x4A63D0
int windowGetButtonID(const char* buttonName)
{
    if (!validCurrentWindow() || buttonName == NULL
        || windows[currentWindow].buttons == NULL) {
        return -1;
    }
    int index;

    for (index = 0; index < windows[currentWindow].buttonsLength; index++) {
        if (compat_stricmp(windows[currentWindow].buttons[index].name, buttonName) == 0) {
            return windows[currentWindow].buttons[index].btn;
        }
    }

    return -1;
}

// 0x4A6434
bool windowSetButtonFlag(const char* buttonName, int value)
{
    if (!validCurrentWindow() || buttonName == NULL) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL) {
        return false;
    }

    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            managedButton->flags |= value;
            return true;
        }
    }

    return false;
}

// 0x4A64C0
void windowRegisterButtonSoundFunc(ButtonCallback* pressFunc, ButtonCallback* releaseFunc, ButtonCallback* disableFunc)
{
    // NOTE: parameters shadowed the globals, so this was a no-op.
    soundPressFunc = pressFunc;
    soundReleaseFunc = releaseFunc;
    soundDisableFunc = disableFunc;
}

// 0x4A64D4
bool windowAddButton(const char* buttonName, int x, int y, int width, int height, int flags)
{
    if (!validCurrentWindow() || buttonName == NULL || buttonName[0] == '\0') {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    int index;
    for (index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            win_delete_button(managedButton->btn);

            if (managedButton->hover != NULL) {
                myfree(managedButton->hover, __FILE__, __LINE__); // "..\int\WINDOW.C", 1754
                managedButton->hover = NULL;
            }

            if (managedButton->field_4C != NULL) {
                myfree(managedButton->field_4C, __FILE__, __LINE__); // "..\int\WINDOW.C", 1755
                managedButton->field_4C = NULL;
            }

            if (managedButton->pressed != NULL) {
                myfree(managedButton->pressed, __FILE__, __LINE__); // "..\int\WINDOW.C", 1756
                managedButton->pressed = NULL;
            }

            if (managedButton->normal != NULL) {
                myfree(managedButton->normal, __FILE__, __LINE__); // "..\int\WINDOW.C", 1757
                managedButton->normal = NULL;
            }

            break;
        }
    }

    if (index == managedWindow->buttonsLength) {
        if (managedWindow->buttons == NULL) {
            managedWindow->buttons = (ManagedButton*)mymalloc(sizeof(*managedWindow->buttons), __FILE__, __LINE__); // "..\int\WINDOW.C", 1764
        } else {
            managedWindow->buttons = (ManagedButton*)myrealloc(managedWindow->buttons, sizeof(*managedWindow->buttons) * (managedWindow->buttonsLength + 1), __FILE__, __LINE__); // "..\int\WINDOW.C", 1767
        }
        managedWindow->buttonsLength += 1;
    }

    {
        long long sx = (long long)(x * managedWindow->field_54);
        long long sy = (long long)(y * managedWindow->field_58);
        long long sw = (long long)(width * managedWindow->field_54);
        long long sh = (long long)(height * managedWindow->field_58);
        if (sw <= 0 || sh <= 0 || sw > 4096 || sh > 4096 || sw * sh > 16LL * 1024 * 1024
            || sx < -4096 || sx > 8192 || sy < -4096 || sy > 8192) {
            return false;
        }
        x = (int)sx; y = (int)sy; width = (int)sw; height = (int)sh;
    }
    ManagedButton* managedButton = &(managedWindow->buttons[index]);
    memset(managedButton, 0, sizeof(*managedButton));
    managedButton->btn = -1;
    strncpy(managedButton->name, buttonName, sizeof(managedButton->name) - 1);
    managedButton->name[sizeof(managedButton->name) - 1] = '\0';
    managedButton->program = NULL;
    managedButton->flags = 0;
    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_BUTTON_UP] = 0;
    managedButton->rightProcs[MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_UP] = 0;
    managedButton->mouseEventCallback = NULL;
    managedButton->rightMouseEventCallback = NULL;
    managedButton->field_50 = 0;
    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_BUTTON_DOWN] = 0;
    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_EXIT] = 0;
    managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_ENTER] = 0;
    managedButton->rightProcs[MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_DOWN] = 0;
    managedButton->width = width;
    managedButton->height = height;
    managedButton->x = x;
    managedButton->y = y;

    unsigned char* normal = (unsigned char*)mymalloc((size_t)width * height, __FILE__, __LINE__); // "..\int\WINDOW.C", 1798
    unsigned char* pressed = (unsigned char*)mymalloc((size_t)width * height, __FILE__, __LINE__); // "..\int\WINDOW.C", 1799

    if ((flags & BUTTON_FLAG_TRANSPARENT) != 0) {
        memset(normal, 0, (size_t)width * height);
        memset(pressed, 0, (size_t)width * height);
    } else {
        setButtonGFX(width, height, normal, pressed, NULL);
    }

    managedButton->btn = win_register_button(
        managedWindow->window,
        x,
        y,
        width,
        height,
        -1,
        -1,
        -1,
        -1,
        normal,
        pressed,
        NULL,
        flags);

    if (soundPressFunc != NULL || soundReleaseFunc != NULL) {
        win_register_button_sound_func(managedButton->btn, soundPressFunc, soundReleaseFunc);
    }

    managedButton->hover = NULL;
    managedButton->pressed = pressed;
    managedButton->normal = normal;
    managedButton->field_18 = flags;
    managedButton->field_4C = NULL;
    win_register_button_func(managedButton->btn, doButtonOn, doButtonOff, doButtonPress, doButtonRelease);
    windowSetButtonFlag(buttonName, 1);

    if ((flags & BUTTON_FLAG_TRANSPARENT) != 0) {
        win_register_button_mask(managedButton->btn, normal);
    }

    return true;
}

// 0x4A68D0
bool windowAddButtonGfx(const char* buttonName, char* pressedFileName, char* normalFileName, char* hoverFileName)
{
    if (!validCurrentWindow() || buttonName == NULL
        || windows[currentWindow].buttons == NULL) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            int width;
            int height;

            if (pressedFileName != NULL) {
                unsigned char* pressed = loadDataFile(pressedFileName, &width, &height);
                if (pressed != NULL && managedButton->pressed != NULL) {
                    drawScaledBuf(managedButton->pressed, managedButton->width, managedButton->height, pressed, width, height);
                    myfree(pressed, __FILE__, __LINE__); // "..\int\WINDOW.C, 1840
                }
            }

            if (normalFileName != NULL) {
                unsigned char* normal = loadDataFile(normalFileName, &width, &height);
                if (normal != NULL && managedButton->normal != NULL) {
                    drawScaledBuf(managedButton->normal, managedButton->width, managedButton->height, normal, width, height);
                    myfree(normal, __FILE__, __LINE__); // "..\int\WINDOW.C, 1848
                }
            }

            if (hoverFileName != NULL) {
                unsigned char* hover = loadDataFile(hoverFileName, &width, &height);
                if (hover != NULL) {
                    if (managedButton->hover == NULL) {
                        managedButton->hover = (unsigned char*)mymalloc(managedButton->height * managedButton->width, __FILE__, __LINE__); // "..\int\WINDOW.C, 1855
                    }

                    drawScaledBuf(managedButton->hover, managedButton->width, managedButton->height, hover, width, height);
                    myfree(hover, __FILE__, __LINE__); // "..\int\WINDOW.C, 1859
                }
            }

            if ((managedButton->field_18 & 0x20) != 0) {
                win_register_button_mask(managedButton->btn, managedButton->normal);
            }

            win_register_button_image(managedButton->btn, managedButton->normal, managedButton->pressed, managedButton->hover, 0);

            return true;
        }
    }

    return false;
}

// 0x4A6A40
int windowAddButtonMask(const char* buttonName, unsigned char* buffer)
{
    if (!validCurrentWindow() || buttonName == NULL || buffer == NULL
        || windows[currentWindow].buttons == NULL) {
        return 0;
    }
    for (int index = 0; index < windows[currentWindow].buttonsLength; index++) {
        ManagedButton* button = &(windows[currentWindow].buttons[index]);
        if (compat_stricmp(button->name, buttonName) == 0) {
            if (button->width <= 0 || button->height <= 0) return 0;
            unsigned char* copy = (unsigned char*)mymalloc((size_t)button->width * button->height, __FILE__, __LINE__);
            memcpy(copy, buffer, (size_t)button->width * button->height);
            myfree(button->field_50, __FILE__, __LINE__);
            button->field_50 = copy;
            win_register_button_mask(button->btn, copy);
            return 1;
        }
    }
    return 0;
}

// 0x4A6AC8
int windowAddButtonBuf(const char* buttonName, unsigned char* normal, unsigned char* pressed, unsigned char* hover, int width, int height, int pitch)
{
    if (!validCurrentWindow() || buttonName == NULL
        || windows[currentWindow].buttons == NULL
        || width <= 0 || height <= 0 || width > 16384 || height > 16384 || pitch < width) {
        return 0;
    }
    for (int index = 0; index < windows[currentWindow].buttonsLength; index++) {
        ManagedButton* button = &(windows[currentWindow].buttons[index]);
        if (compat_stricmp(button->name, buttonName) == 0) {
            if (button->width <= 0 || button->height <= 0) return 0;
            size_t size = (size_t)button->width * button->height;
            if (normal != NULL) {
                if (button->normal == NULL) button->normal = (unsigned char*)mymalloc(size, __FILE__, __LINE__);
                memset(button->normal, 0, size);
                drawScaled(button->normal, button->width, button->height, button->width, normal, width, height, pitch);
            }
            if (pressed != NULL) {
                if (button->pressed == NULL) button->pressed = (unsigned char*)mymalloc(size, __FILE__, __LINE__);
                memset(button->pressed, 0, size);
                drawScaled(button->pressed, button->width, button->height, button->width, pressed, width, height, pitch);
            }
            if (hover != NULL) {
                if (button->hover == NULL) button->hover = (unsigned char*)mymalloc(size, __FILE__, __LINE__);
                memset(button->hover, 0, size);
                drawScaled(button->hover, button->width, button->height, button->width, hover, width, height, pitch);
            }
            if ((button->field_18 & 0x20) != 0) {
                win_register_button_mask(button->btn, button->normal);
            }
            win_register_button_image(button->btn, button->normal, button->pressed, button->hover, 0);
            return 1;
        }
    }
    return 0;
}

// 0x4A6C1C
bool windowAddButtonProc(const char* buttonName, Program* program, int mouseEnterProc, int mouseExitProc, int mouseDownProc, int mouseUpProc)
{
    if (!validCurrentWindow() || buttonName == NULL) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL) {
        return false;
    }

    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_ENTER] = mouseEnterProc < 0 ? 0 : mouseEnterProc;
            managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_EXIT] = mouseExitProc < 0 ? 0 : mouseExitProc;
            managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_BUTTON_DOWN] = mouseDownProc < 0 ? 0 : mouseDownProc;
            managedButton->procs[MANAGED_BUTTON_MOUSE_EVENT_BUTTON_UP] = mouseUpProc < 0 ? 0 : mouseUpProc;
            managedButton->program = program;
            return true;
        }
    }

    return false;
}

// 0x4A6CB4
bool windowAddButtonRightProc(const char* buttonName, Program* program, int rightMouseDownProc, int rightMouseUpProc)
{
    if (!validCurrentWindow() || buttonName == NULL) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL) {
        return false;
    }

    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            managedButton->rightProcs[MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_UP] = rightMouseUpProc < 0 ? 0 : rightMouseUpProc;
            managedButton->rightProcs[MANAGED_BUTTON_RIGHT_MOUSE_EVENT_BUTTON_DOWN] = rightMouseDownProc < 0 ? 0 : rightMouseDownProc;
            managedButton->program = program;
            return true;
        }
    }

    return false;
}

// 0x4A6D38
bool windowAddButtonCfunc(const char* buttonName, ManagedButtonMouseEventCallback* callback, void* userData)
{
    if (!validCurrentWindow() || buttonName == NULL) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL) {
        return false;
    }

    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            managedButton->mouseEventCallbackUserData = userData;
            managedButton->mouseEventCallback = callback;
            return true;
        }
    }

    return false;
}

// 0x4A6DB4
bool windowAddButtonRightCfunc(const char* buttonName, ManagedButtonMouseEventCallback* callback, void* userData)
{
    if (!validCurrentWindow() || buttonName == NULL) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL) {
        return false;
    }

    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            managedButton->rightMouseEventCallback = callback;
            managedButton->rightMouseEventCallbackUserData = userData;
            win_register_right_button(managedButton->btn, -1, -1, doRightButtonPress, doRightButtonRelease);
            return true;
        }
    }

    return false;
}

// 0x4A6E4C
bool windowAddButtonText(const char* buttonName, const char* text)
{
    return windowAddButtonTextWithOffsets(buttonName, text, 2, 2, 0, 0);
}

// 0x4A6E64
static void drawButtonText(unsigned char* image, int buttonWidth, int buttonHeight,
    const char* text, int offsetX, int offsetY)
{
    if (image == NULL || buttonWidth <= 0 || buttonHeight <= 0) return;
    int textWidth = text_width(text) + 1;
    int textHeight = text_height() + 1;
    if (textWidth <= 0 || textHeight <= 0 || textWidth > 16384 || textHeight > 4096) return;
    unsigned char* buffer = (unsigned char*)mymalloc((size_t)textWidth * textHeight, __FILE__, __LINE__);
    int x = (buttonWidth - textWidth) / 2 + offsetX;
    int y = (buttonHeight - textHeight) / 2 + offsetY;
    int srcX = 0;
    int srcY = 0;
    int blitWidth = textWidth;
    int blitHeight = textHeight;
    if (x < 0) { srcX = -x; blitWidth += x; x = 0; }
    if (y < 0) { srcY = -y; blitHeight += y; y = 0; }
    if (x + blitWidth > buttonWidth) blitWidth = buttonWidth - x;
    if (y + blitHeight > buttonHeight) blitHeight = buttonHeight - y;
    if (blitWidth <= 0 || blitHeight <= 0 || srcX >= textWidth || srcY >= textHeight) {
        myfree(buffer, __FILE__, __LINE__);
        return;
    }
    // Seed buffer with the button image under the text, render text into
    // the full-size buffer, then blit only the clipped region back.
    memset(buffer, 0, (size_t)textWidth * textHeight);
    buf_to_buf(image + buttonWidth * y + x, blitWidth, blitHeight, buttonWidth,
        buffer + srcY * textWidth + srcX, textWidth);
    text_to_buf(buffer, text, textWidth, textWidth,
        windowGetTextColor() + windowGetTextFlags());
    trans_buf_to_buf(buffer + srcY * textWidth + srcX, blitWidth, blitHeight, textWidth,
        image + buttonWidth * y + x, buttonWidth);
    myfree(buffer, __FILE__, __LINE__);
}

bool windowAddButtonTextWithOffsets(const char* buttonName, const char* text, int pressedImageOffsetX, int pressedImageOffsetY, int normalImageOffsetX, int normalImageOffsetY)
{
    if (!validCurrentWindow() || buttonName == NULL || text == NULL) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->buttons == NULL) {
        return false;
    }
    for (int index = 0; index < managedWindow->buttonsLength; index++) {
        ManagedButton* managedButton = &(managedWindow->buttons[index]);
        if (compat_stricmp(managedButton->name, buttonName) == 0) {
            drawButtonText(managedButton->normal, managedButton->width, managedButton->height,
                text, normalImageOffsetX, normalImageOffsetY);
            drawButtonText(managedButton->pressed, managedButton->width, managedButton->height,
                text, pressedImageOffsetX, pressedImageOffsetY);
            if ((managedButton->field_18 & 0x20) != 0) {
                win_register_button_mask(managedButton->btn, managedButton->normal);
            }
            win_register_button_image(managedButton->btn, managedButton->normal, managedButton->pressed, managedButton->hover, 0);
            return true;
        }
    }
    return false;
}

// 0x4A7194
bool windowFill(float r, float g, float b)
{
    if (!validCurrentWindow()) return false;
    win_fill(windowGetGNWID(), 0, 0, windowWidth(), windowHeight(),
        colorTable[colorIndexFromRgb(r, g, b)]);
    return true;
}

// 0x4A7230
bool windowFillRect(int x, int y, int width, int height, float r, float g, float b)
{
    if (!validCurrentWindow()) return false;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    long long sx = (long long)(x * managedWindow->field_54);
    long long sy = (long long)(y * managedWindow->field_58);
    long long sw = (long long)(width * managedWindow->field_54);
    long long sh = (long long)(height * managedWindow->field_58);
    if (sw <= 0 || sh <= 0) return false;
    if (sx < 0) { sw += sx; sx = 0; }
    if (sy < 0) { sh += sy; sy = 0; }
    if (sx + sw > managedWindow->width) sw = managedWindow->width - sx;
    if (sy + sh > managedWindow->height) sh = managedWindow->height - sy;
    if (sw <= 0 || sh <= 0) return false;
    win_fill(windowGetGNWID(), (int)sx, (int)sy, (int)sw, (int)sh,
        colorTable[colorIndexFromRgb(r, g, b)]);
    return true;
}

// TODO: There is a value returned, not sure which one - could be either
// currentRegionIndex or points array. For now it can be safely ignored since
// the only caller of this function is op_addregion, which ignores the returned
// value.
//
// 0x4A7320
void windowEndRegion()
{
    if (!validCurrentWindow()) return;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->regions == NULL
        || managedWindow->currentRegionIndex < 0
        || managedWindow->currentRegionIndex >= managedWindow->regionsLength) {
        return;
    }
    Region* region = managedWindow->regions[managedWindow->currentRegionIndex];
    if (region == NULL || region->points == NULL || region->pointsLength <= 0) {
        return;
    }
    windowAddRegionPoint(region->points->x, region->points->y, false);
    regionSetBound(region);
}

// 0x4A7380
void* windowRegionGetUserData(const char* windowRegionName)
{
    int index;
    char* regionName;

    if (!validCurrentWindow() || windowRegionName == NULL
        || windows[currentWindow].regions == NULL) {
        return NULL;
    }
    for (index = 0; index < windows[currentWindow].regionsLength; index++) {
        if (windows[currentWindow].regions[index] == NULL) continue;
        regionName = windows[currentWindow].regions[index]->name;
        if (compat_stricmp(regionName, windowRegionName) == 0) {
            return regionGetUserData(windows[currentWindow].regions[index]);
        }
    }

    return NULL;
}

// 0x4A73F0
void windowRegionSetUserData(const char* windowRegionName, void* userData)
{
    int index;
    char* regionName;

    if (!validCurrentWindow() || windowRegionName == NULL
        || windows[currentWindow].regions == NULL) {
        return;
    }
    for (index = 0; index < windows[currentWindow].regionsLength; index++) {
        if (windows[currentWindow].regions[index] == NULL) continue;
        regionName = windows[currentWindow].regions[index]->name;
        if (compat_stricmp(regionName, windowRegionName) == 0) {
            regionSetUserData(windows[currentWindow].regions[index], userData);
            return;
        }
    }
}

// 0x4A7464
bool windowCheckRegionExists(const char* regionName)
{
    if (regionName == NULL || currentWindow == -1) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->window == -1) {
        return false;
    }

    for (int index = 0; index < managedWindow->regionsLength; index++) {
        Region* region = managedWindow->regions[index];
        if (region != NULL) {
            if (compat_stricmp(regionGetName(region), regionName) == 0) {
                return true;
            }
        }
    }

    return false;
}

// 0x4A74D8
bool windowStartRegion(int initialCapacity)
{
    if (!validCurrentWindow()) {
        return false;
    }

    int newRegionIndex;
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->regions == NULL) {
        managedWindow->regions = (Region**)mymalloc(sizeof(Region*), __FILE__, __LINE__); // "..\int\WINDOW.C", 2173
        managedWindow->regionsLength = 1;
        newRegionIndex = 0;
    } else {
        newRegionIndex = 0;
        for (int index = 0; index < managedWindow->regionsLength; index++) {
            if (managedWindow->regions[index] == NULL) {
                break;
            }
            newRegionIndex++;
        }

        if (newRegionIndex == managedWindow->regionsLength) {
            managedWindow->regions = (Region**)myrealloc(managedWindow->regions, sizeof(Region*) * (managedWindow->regionsLength + 1), __FILE__, __LINE__); // "..\int\WINDOW.C", 2184
            managedWindow->regionsLength++;
        }
    }

    if (managedWindow->regionsLength > 100000) return false;
    Region* newRegion;
    if (initialCapacity > 0) {
        if (initialCapacity > 1000000) initialCapacity = 1000000;
        newRegion = allocateRegion(initialCapacity + 1);
    } else {
        newRegion = NULL;
    }

    managedWindow->regions[newRegionIndex] = newRegion;
    managedWindow->currentRegionIndex = newRegionIndex;

    return true;
}

// 0x4A7644
bool windowAddRegionPoint(int x, int y, bool a3)
{
    if (!validCurrentWindow()) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->regions == NULL
        || managedWindow->currentRegionIndex < 0
        || managedWindow->currentRegionIndex >= managedWindow->regionsLength) {
        return false;
    }
    Region* region = managedWindow->regions[managedWindow->currentRegionIndex];
    if (region == NULL) {
        region = managedWindow->regions[managedWindow->currentRegionIndex] = allocateRegion(1);
    }

    if (a3) {
        x = (int)(x * managedWindow->field_54);
        y = (int)(y * managedWindow->field_58);
    }

    regionAddPoint(region, x, y);

    return true;
}

// 0x4A772C
int windowAddRegionRect(int a1, int a2, int a3, int a4, int a5)
{
    windowAddRegionPoint(a1, a2, a5);
    windowAddRegionPoint(a3, a2, a5);
    windowAddRegionPoint(a3, a4, a5);
    windowAddRegionPoint(a1, a4, a5);

    return 0;
}

// 0x4A7774
int windowAddRegionCfunc(const char* regionName, RegionMouseEventCallback* callback, void* userData)
{
    int index;
    Region* region;

    if (!validCurrentWindow() || regionName == NULL
        || windows[currentWindow].regions == NULL) {
        return 0;
    }

    for (index = 0; index < windows[currentWindow].regionsLength; index++) {
        region = windows[currentWindow].regions[index];
        if (region != NULL && compat_stricmp(region->name, regionName) == 0) {
            region->mouseEventCallback = callback;
            region->mouseEventCallbackUserData = userData;
            return 1;
        }
    }

    return 0;
}

// 0x4A7804
int windowAddRegionRightCfunc(const char* regionName, RegionMouseEventCallback* callback, void* userData)
{
    int index;
    Region* region;

    if (!validCurrentWindow() || regionName == NULL
        || windows[currentWindow].regions == NULL) {
        return 0;
    }

    for (index = 0; index < windows[currentWindow].regionsLength; index++) {
        region = windows[currentWindow].regions[index];
        if (region != NULL && compat_stricmp(region->name, regionName) == 0) {
            region->rightMouseEventCallback = callback;
            region->rightMouseEventCallbackUserData = userData;
            return 1;
        }
    }

    return 0;
}

// 0x4A7894
bool windowAddRegionProc(const char* regionName, Program* program, int a3, int a4, int a5, int a6)
{
    if (regionName == NULL || currentWindow == -1) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    for (int index = 0; index < managedWindow->regionsLength; index++) {
        Region* region = managedWindow->regions[index];
        if (region != NULL) {
            if (compat_stricmp(region->name, regionName) == 0) {
                region->procs[2] = a3 < 0 ? 0 : a3;
                region->procs[3] = a4 < 0 ? 0 : a4;
                region->procs[0] = a5 < 0 ? 0 : a5;
                region->procs[1] = a6 < 0 ? 0 : a6;
                region->program = program;
                return true;
            }
        }
    }

    return false;
}

// 0x4A7960
bool windowAddRegionRightProc(const char* regionName, Program* program, int a3, int a4)
{
    if (regionName == NULL || currentWindow == -1) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    for (int index = 0; index < managedWindow->regionsLength; index++) {
        Region* region = managedWindow->regions[index];
        if (region != NULL) {
            if (compat_stricmp(region->name, regionName) == 0) {
                region->rightProcs[0] = a3 < 0 ? 0 : a3;
                region->rightProcs[1] = a4 < 0 ? 0 : a4;
                region->program = program;
                return true;
            }
        }
    }

    return false;
}

// 0x4A7A00
bool windowSetRegionFlag(const char* regionName, int value)
{
    if (regionName != NULL && validCurrentWindow()
        && windows[currentWindow].regions != NULL) {
        ManagedWindow* managedWindow = &(windows[currentWindow]);
        for (int index = 0; index < managedWindow->regionsLength; index++) {
            Region* region = managedWindow->regions[index];
            if (region != NULL) {
                if (compat_stricmp(region->name, regionName) == 0) {
                    regionSetFlag(region, value);
                    return true;
                }
            }
        }
    }

    return false;
}

// 0x4A7A7C
bool windowAddRegionName(const char* regionName)
{
    if (!validCurrentWindow() || regionName == NULL) {
        return false;
    }
    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->regions == NULL
        || managedWindow->currentRegionIndex < 0
        || managedWindow->currentRegionIndex >= managedWindow->regionsLength) {
        return false;
    }
    Region* region = managedWindow->regions[managedWindow->currentRegionIndex];
    if (region == NULL) {
        return false;
    }

    for (int index = 0; index < managedWindow->regionsLength; index++) {
        if (index != managedWindow->currentRegionIndex) {
            Region* other = managedWindow->regions[index];
            if (other != NULL) {
                if (compat_stricmp(regionGetName(other), regionName) == 0) {
                    regionDelete(other);
                    managedWindow->regions[index] = NULL;
                    break;
                }
            }
        }
    }

    regionAddName(region, regionName);

    return true;
}

// Delete region with the specified name or all regions if it's NULL.
//
// 0x4A7B7C
bool windowDeleteRegion(const char* regionName)
{
    if (!validCurrentWindow()) {
        return false;
    }

    ManagedWindow* managedWindow = &(windows[currentWindow]);
    if (managedWindow->window == -1) {
        return false;
    }

    if (regionName != NULL) {
        for (int index = 0; index < managedWindow->regionsLength; index++) {
            Region* region = managedWindow->regions[index];
            if (region != NULL) {
                if (compat_stricmp(regionGetName(region), regionName) == 0) {
                    regionDelete(region);
                    managedWindow->regions[index] = NULL;
                    managedWindow->field_38++;
                    return true;
                }
            }
        }
        return false;
    }

    managedWindow->field_38++;

    if (managedWindow->regions != NULL) {
        for (int index = 0; index < managedWindow->regionsLength; index++) {
            Region* region = managedWindow->regions[index];
            if (region != NULL) {
                regionDelete(region);
            }
        }

        myfree(managedWindow->regions, __FILE__, __LINE__); // "..\int\WINDOW.C", 2359

        managedWindow->regions = NULL;
        managedWindow->regionsLength = 0;
    }

    return true;
}

// 0x4A7CF4
void updateWindows()
{
    movieUpdate();
    mousemgrUpdate();
    checkAllRegions();
    update_widgets();
}

// 0x4A7D08
int windowMoviePlaying()
{
    return moviePlaying();
}

// 0x4A7D10
bool windowSetMovieFlags(int flags)
{
    if (movieSetFlags(flags) != 0) {
        return false;
    }

    return true;
}

// 0x4A7D20
bool windowPlayMovie(char* filePath)
{
    int wid;

    // NOTE: Uninline.
    wid = windowGetGNWID();
    if (wid == -1 || filePath == NULL) return false;
    if (movieRun(wid, filePath) != 0) {
        return false;
    }

    return true;
}

// 0x4A7D54
bool windowPlayMovieRect(char* filePath, int a2, int a3, int a4, int a5)
{
    int wid;

    // NOTE: Uninline.
    wid = windowGetGNWID();
    if (wid == -1 || filePath == NULL) return false;
    if (movieRunRect(wid, filePath, a2, a3, a4, a5) != 0) {
        return false;
    }

    return true;
}

// 0x4A7D98
void windowStopMovie()
{
    movieStop();
}

// 0x4A7E7C
void drawScaled(unsigned char* dest, int destWidth, int destHeight, int destPitch, unsigned char* src, int srcWidth, int srcHeight, int srcPitch)
{
    if (dest == NULL || src == NULL
        || destWidth <= 0 || destHeight <= 0 || srcWidth <= 0 || srcHeight <= 0
        || destWidth > 16384 || destHeight > 16384 || srcWidth > 16384 || srcHeight > 16384
        || destPitch < destWidth || srcPitch < srcWidth) {
        return;
    }
    if (destWidth == srcWidth && destHeight == srcHeight) {
        buf_to_buf(src, srcWidth, srcHeight, srcPitch, dest, destPitch);
        return;
    }
    // Nearest-neighbour with 64-bit mapping; the original 16.16 fixed
    // point divided by destWidth (zero crash) and overflowed the shift
    // for large sources.
    for (int y = 0; y < destHeight; y++) {
        int srcY = (int)(((long long)y * srcHeight) / destHeight);
        const unsigned char* srcRow = src + (size_t)srcY * srcPitch;
        unsigned char* destRow = dest + (size_t)y * destPitch;
        for (int x = 0; x < destWidth; x++) {
            int srcX = (int)(((long long)x * srcWidth) / destWidth);
            destRow[x] = srcRow[srcX];
        }
    }
}

// 0x4A80A4
void drawScaledBuf(unsigned char* dest, int destWidth, int destHeight, unsigned char* src, int srcWidth, int srcHeight)
{
    drawScaled(dest, destWidth, destHeight, destWidth, src, srcWidth, srcHeight, srcWidth);
}

// 0x4A82AC
void alphaBltBuf(unsigned char* src, int srcWidth, int srcHeight, int srcPitch, unsigned char* alphaWindowBuffer, unsigned char* alphaBuffer, unsigned char* dest, int destPitch)
{
    if (src == NULL || alphaWindowBuffer == NULL || alphaBuffer == NULL || dest == NULL
        || srcWidth <= 0 || srcHeight <= 0 || srcWidth > 16384 || srcHeight > 16384
        || srcPitch < srcWidth || destPitch < srcWidth) {
        return;
    }
    for (int y = 0; y < srcHeight; y++) {
        int x = 0;
        while (x < srcWidth) {
            int rle = (alphaBuffer[0] << 8) + alphaBuffer[1];
            alphaBuffer += 2;
            int kind = rle & 0xC000;
            rle &= ~0xC000;
            // A run may not cross the row boundary.
            if (rle > srcWidth - x) {
                rle = srcWidth - x;
            }
            if (rle <= 0) {
                break;
            }
            if (kind == 0x4000) {
                memcpy(dest, src, rle);
            } else if (kind == 0) {
                for (int index = 0; index < rle; index++) {
                    unsigned char* v1 = &(cmap[src[index] * 3]);
                    unsigned char* v2 = &(cmap[alphaWindowBuffer[index] * 3]);
                    unsigned char alpha = alphaBuffer[index];
                    unsigned int r = alphaBlendTable[((v1[0] > 63 ? 63 : v1[0]) << 8) | alpha]
                        + alphaBlendTable[((v2[0] > 63 ? 63 : v2[0]) << 8) | alpha];
                    unsigned int g = alphaBlendTable[((v1[1] > 63 ? 63 : v1[1]) << 8) | alpha]
                        + alphaBlendTable[((v2[1] > 63 ? 63 : v2[1]) << 8) | alpha];
                    unsigned int b = alphaBlendTable[((v1[2] > 63 ? 63 : v1[2]) << 8) | alpha]
                        + alphaBlendTable[((v2[2] > 63 ? 63 : v2[2]) << 8) | alpha];
                    if (r > 31) r = 31;
                    if (g > 31) g = 31;
                    if (b > 31) b = 31;
                    dest[index] = colorTable[(r << 10) | (g << 5) | b];
                }
                alphaBuffer += rle;
                if ((rle & 1) != 0) {
                    alphaBuffer++;
                }
            }
            src += rle;
            dest += rle;
            alphaWindowBuffer += rle;
            x += rle;
        }
        src += srcPitch - srcWidth;
        dest += destPitch - srcWidth;
        alphaWindowBuffer += srcPitch - srcWidth;
    }
}

// 0x4A8A98
void fillBuf3x3(unsigned char* src, int srcWidth, int srcHeight, unsigned char* dest, int destWidth, int destHeight)
{
    if (src == NULL || dest == NULL || srcWidth < 3 || srcHeight < 3
        || destWidth <= 0 || destHeight <= 0
        || srcWidth > 16384 || srcHeight > 16384 || destWidth > 16384 || destHeight > 16384) {
        return;
    }
    int chunkWidth = srcWidth / 3;
    int chunkHeight = srcHeight / 3;
    if (chunkWidth <= 0 || chunkHeight <= 0) {
        return;
    }
    if (destWidth < chunkWidth || destHeight < chunkHeight) {
        // Too small for 9-slice: tile the centre chunk clipped.
        int w = destWidth < chunkWidth ? destWidth : chunkWidth;
        int h = destHeight < chunkHeight ? destHeight : chunkHeight;
        buf_to_buf(src + srcWidth * chunkHeight + chunkWidth, w, h, srcWidth, dest, destWidth);
        return;
    }

    // Middle Middle
    unsigned char* ptr = src + srcWidth * chunkHeight + chunkWidth;
    for (int x = 0; x < destWidth; x += chunkWidth) {
        for (int y = 0; y < destHeight; y += chunkHeight) {
            int middleWidth;
            if (x + chunkWidth >= destWidth) {
                middleWidth = destWidth - x;
            } else {
                middleWidth = chunkWidth;
            }
            int middleY = y + chunkHeight;
            if (middleY >= destHeight) {
                middleY = destHeight;
            }
            buf_to_buf(ptr,
                middleWidth,
                middleY - y,
                srcWidth,
                dest + destWidth * y + x,
                destWidth);
        }
    }

    // Middle Column
    for (int x = 0; x < destWidth; x += chunkWidth) {
        // Top Middle
        int topMiddleX = chunkWidth + x;
        if (topMiddleX >= destWidth) {
            topMiddleX = destWidth;
        }
        int topMiddleHeight = chunkHeight;
        if (topMiddleHeight >= destHeight) {
            topMiddleHeight = destHeight;
        }
        buf_to_buf(src + chunkWidth,
            topMiddleX - x,
            topMiddleHeight,
            srcWidth,
            dest + x,
            destWidth);

        // Bottom Middle
        int bottomMiddleX = chunkWidth + x;
        if (bottomMiddleX >= destWidth) {
            bottomMiddleX = destWidth;
        }
        buf_to_buf(src + srcWidth * 2 * chunkHeight + chunkWidth,
            bottomMiddleX - x,
            destHeight - (destHeight - chunkHeight),
            srcWidth,
            dest + destWidth * (destHeight - chunkHeight) + x,
            destWidth);
    }

    // Middle Row
    for (int y = 0; y < destHeight; y += chunkHeight) {
        // Middle Left
        int middleLeftWidth = chunkWidth;
        if (middleLeftWidth >= destWidth) {
            middleLeftWidth = destWidth;
        }
        int middleLeftY = chunkHeight + y;
        if (middleLeftY >= destHeight) {
            middleLeftY = destHeight;
        }
        buf_to_buf(src + srcWidth * chunkHeight,
            middleLeftWidth,
            middleLeftY - y,
            srcWidth,
            dest + destWidth * y,
            destWidth);

        // Middle Right
        int middleRightY = chunkHeight + y;
        if (middleRightY >= destHeight) {
            middleRightY = destHeight;
        }
        buf_to_buf(src + 2 * chunkWidth + srcWidth * chunkHeight,
            destWidth - (destWidth - chunkWidth),
            middleRightY - y,
            srcWidth,
            dest + destWidth * y + destWidth - chunkWidth,
            destWidth);
    }

    // Top Left
    int topLeftWidth = chunkWidth;
    if (topLeftWidth >= destWidth) {
        topLeftWidth = destWidth;
    }
    int topLeftHeight = chunkHeight;
    if (topLeftHeight >= destHeight) {
        topLeftHeight = destHeight;
    }
    buf_to_buf(src,
        topLeftWidth,
        topLeftHeight,
        srcWidth,
        dest,
        destWidth);

    // Bottom Left
    int bottomLeftHeight = chunkHeight;
    if (chunkHeight >= destHeight) {
        bottomLeftHeight = destHeight;
    }
    buf_to_buf(src + srcWidth * 2 * chunkHeight,
        chunkWidth,
        bottomLeftHeight,
        srcWidth,
        dest + destWidth * (destHeight - chunkHeight),
        destWidth);

    // Top Right
    int topRightWidth = chunkWidth;
    if (chunkWidth >= destWidth) {
        topRightWidth = destWidth;
    }
    buf_to_buf(src + chunkWidth * 2,
        topRightWidth,
        chunkHeight,
        srcWidth,
        dest + destWidth - chunkWidth,
        destWidth);

    // Bottom Right
    buf_to_buf(src + 2 * chunkWidth + srcWidth * 2 * chunkHeight,
        destWidth - (destWidth - chunkWidth),
        destHeight - (destHeight - chunkHeight),
        srcWidth,
        dest + destWidth * (destHeight - chunkHeight) + (destWidth - chunkWidth),
        destWidth);
}

// 0x4A90B4
int windowEnableCheckRegion()
{
    checkRegionEnable = 1;
    return 1;
}

// 0x4A90C4
int windowDisableCheckRegion()
{
    checkRegionEnable = 0;
    return 1;
}

// 0x4A90D4
int windowSetHoldTime(int value)
{
    holdTime = value < 0 ? 0 : (value > 60000 ? 60000 : value);
    return 1;
}

// 0x4A90E0
int windowAddTextRegion(int x, int y, int width, int font, int textAlignment, int textFlags, int backgroundColor)
{
    if (currentWindow == -1) {
        return -1;
    }

    if (windows[currentWindow].window == -1) {
        return -1;
    }

    return win_add_text_region(windows[currentWindow].window,
        x,
        y,
        width,
        font,
        textAlignment,
        textFlags,
        backgroundColor);
}

// 0x4A913C
int windowPrintTextRegion(int textRegionId, char* string)
{
    if (textRegionId < 0 || string == NULL) return 0;
    return win_print_text_region(textRegionId, string);
}

// 0x4A9144
int windowUpdateTextRegion(int textRegionId)
{
    return win_update_text_region(textRegionId);
}

// 0x4A914C
int windowDeleteTextRegion(int textRegionId)
{
    return win_delete_text_region(textRegionId);
}

// 0x4A9154
int windowTextRegionStyle(int textRegionId, int font, int textAlignment, int textFlags, int backgroundColor)
{
    return win_text_region_style(textRegionId, font, textAlignment, textFlags, backgroundColor);
}

// 0x4A916C
int windowAddTextInputRegion(int textRegionId, char* text, int a3, int a4)
{
    if (textRegionId < 0 || text == NULL) return -1;
    return win_add_text_input_region(textRegionId, text, a3, a4);
}

// 0x4A9174
int windowDeleteTextInputRegion(int textInputRegionId)
{
    if (textInputRegionId != -1) {
        return win_delete_text_input_region(textInputRegionId);
    }

    if (!validCurrentWindow()) {
        return 0;
    }
    return win_delete_all_text_input_regions(windows[currentWindow].window);
}

// 0x4A91B8
int windowSetTextInputDeleteFunc(int textInputRegionId, TextInputRegionDeleteFunc* deleteFunc, void* userData)
{
    return win_set_text_input_delete_func(textInputRegionId, deleteFunc, userData);
}

} // namespace fallout
