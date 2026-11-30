/*
    Copyright 2016-2025 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include <QKeyEvent>
#include <SDL2/SDL.h>

#include <iterator>

#include "Platform.h"
#include "SDL_gamecontroller.h"
#include "SDL_sensor.h"
#include "main.h"
#include "Config.h"
#include "DoubleShot.h"

using namespace melonDS;

const char* EmuInstance::buttonNames[12] =
{
    "A",
    "B",
    "Select",
    "Start",
    "Right",
    "Left",
    "Up",
    "Down",
    "R",
    "L",
    "X",
    "Y"
};

// Match the DS face button positions to SDL's standard controller layout.
static constexpr SDL_GameControllerButton StandardGamepadButtons[] =
{
    SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_A,
    SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START,
    SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
    SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN,
    SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
    SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_X,
};
static_assert(std::size(StandardGamepadButtons) == std::size(EmuInstance::buttonNames));

const char* EmuInstance::hotkeyNames[HK_MAX] =
{
    "HK_Lid",
    "HK_Mic",
    "HK_Pause",
    "HK_Reset",
    "HK_FastForward",
    "HK_FrameLimitToggle",
    "HK_FullscreenToggle",
    "HK_SwapScreens",
    "HK_SwapScreenEmphasis",
    "HK_SolarSensorDecrease",
    "HK_SolarSensorIncrease",
    "HK_FrameStep",
    "HK_PowerButton",
    "HK_VolumeUp",
    "HK_VolumeDown",
    "HK_SlowMo",
    "HK_FastForwardToggle",
    "HK_SlowMoToggle",
    "HK_GuitarGripGreen",
    "HK_GuitarGripRed",
    "HK_GuitarGripYellow",
    "HK_GuitarGripBlue",
    "HK_GuitarGripStrumUp",
    "HK_GuitarGripStrumDown",
    "HK_RotateScreen0",
    "HK_RotateScreen90",
    "HK_RotateScreen180",
    "HK_RotateScreen270",
    "HK_HotSwapGBACart",
};

std::shared_ptr<SDL_mutex> EmuInstance::joyMutexGlobal = nullptr;


void EmuInstance::inputInit()
{
    if (!joyMutexGlobal)
    {
        SDL_mutex* mutex = SDL_CreateMutex();
        joyMutexGlobal = std::shared_ptr<SDL_mutex>(mutex, SDL_DestroyMutex);
    }
    joyMutex = joyMutexGlobal;

    keyInputMask = 0xFFF;
    joyInputMask = 0xFFF;
    inputMask = 0xFFF;

    keyHotkeyMask = 0;
    joyHotkeyMask = 0;
    hotkeyMask = 0;
    lastHotkeyMask = 0;

    isTouching = false;
    touchX = 0;
    touchY = 0;

    joystick = nullptr;
    controller = nullptr;
    hasRumble = false;
    hasAccelerometer = false;
    hasGyroscope = false;
    isRumbling = false;

    inputLoadConfig();
}

void EmuInstance::inputDeInit()
{
    SDL_LockMutex(joyMutex.get());
    closeJoystick();
    SDL_UnlockMutex(joyMutex.get());
}

void EmuInstance::inputLoadConfig()
{
    SDL_LockMutex(joyMutex.get());

    Config::Table keycfg = localCfg.GetTable("Keyboard");
    Config::Table joycfg = localCfg.GetTable("Joystick");

    for (int i = 0; i < 12; i++)
    {
        keyMapping[i] = keycfg.GetInt(buttonNames[i]);
        joyMapping[i] = joycfg.GetInt(buttonNames[i]);
    }
    useStandardGamepad = localCfg.GetBool("Input.UseStandardGamepad");

    for (int i = 0; i < HK_MAX; i++)
    {
        hkKeyMapping[i] = keycfg.GetInt(hotkeyNames[i]);
        hkJoyMapping[i] = joycfg.GetInt(hotkeyNames[i]);
    }

    setJoystick(localCfg.GetInt("JoystickID"));
    SDL_UnlockMutex(joyMutex.get());
}

void EmuInstance::inputRumbleStart(melonDS::u32 len_ms)
{
    SDL_LockMutex(joyMutex.get());

    if (controller && hasRumble && !isRumbling)
    {
        SDL_GameControllerRumble(controller, 0xFFFF, 0xFFFF, len_ms);
        isRumbling = true;
    }

    SDL_UnlockMutex(joyMutex.get());
}

void EmuInstance::inputRumbleStop()
{
    SDL_LockMutex(joyMutex.get());

    if (controller && hasRumble && isRumbling)
    {
        SDL_GameControllerRumble(controller, 0, 0, 0);
        isRumbling = false;
    }

    SDL_UnlockMutex(joyMutex.get());
}

float EmuInstance::inputMotionQuery(melonDS::Platform::MotionQueryType type)
{
    if (DoubleShot::Owns(this) && DoubleShot::IsController(joystick) && DoubleShot::Connected())
        return DoubleShot::Motion(static_cast<int>(type));
    float values[3];
    SDL_LockMutex(joyMutex.get());
    if (type <= melonDS::Platform::MotionAccelerationZ)
    {
        if (controller && hasAccelerometer)
        {
            if (SDL_GameControllerGetSensorData(controller, SDL_SENSOR_ACCEL, values, 3) == 0)
            {
                // Map values from DS console orientation to SDL controller orientation.
                SDL_UnlockMutex(joyMutex.get());
                switch (type)
                {
                case melonDS::Platform::MotionAccelerationX:
                    return values[0];
                case melonDS::Platform::MotionAccelerationY:
                    return -values[2];
                case melonDS::Platform::MotionAccelerationZ:
                    return values[1];
                }
            }
        }
    }
    else if (type <= melonDS::Platform::MotionRotationZ)
    {
        if (controller && hasGyroscope)
        {
            if (SDL_GameControllerGetSensorData(controller, SDL_SENSOR_GYRO, values, 3) == 0)
            {
                // Map values from DS console orientation to SDL controller orientation.
                SDL_UnlockMutex(joyMutex.get());
                switch (type)
                {
                case melonDS::Platform::MotionRotationX:
                    return values[0];
                case melonDS::Platform::MotionRotationY:
                    return -values[2];
                case melonDS::Platform::MotionRotationZ:
                    return values[1];
                }
            }
        }
    }
    SDL_UnlockMutex(joyMutex.get());
    if (type == melonDS::Platform::MotionAccelerationZ)
        return SDL_STANDARD_GRAVITY;
    return 0.0f;
}


void EmuInstance::setJoystick(int id)
{
    SDL_LockMutex(joyMutex.get());
    joystickID = id < 0 ? 0 : id;
    openJoystick();
    SDL_UnlockMutex(joyMutex.get());
}

void EmuInstance::openJoystick()
{
    closeJoystick();

    // A virtual controller may appear after the first physical controller.
    // Keep the selected slot so the next input poll can open it.
    if (joystickID >= SDL_NumJoysticks())
        return;

    joystick = SDL_JoystickOpen(joystickID);

    if (joystick && SDL_IsGameController(joystickID))
    {
        controller = SDL_GameControllerOpen(joystickID);
    }

    if (controller)
    {
        if (SDL_GameControllerHasRumble(controller))
        {
            hasRumble = true;
        }
        if (SDL_GameControllerHasSensor(controller, SDL_SENSOR_ACCEL))
        {
            hasAccelerometer = SDL_GameControllerSetSensorEnabled(controller, SDL_SENSOR_ACCEL, SDL_TRUE) == 0;
        }
        if (SDL_GameControllerHasSensor(controller, SDL_SENSOR_GYRO))
        {
            hasGyroscope = SDL_GameControllerSetSensorEnabled(controller, SDL_SENSOR_GYRO, SDL_TRUE) == 0;
        }
    }
}

void EmuInstance::closeJoystick()
{
    if (controller)
    {
        SDL_GameControllerClose(controller);
        controller = nullptr;
        hasRumble = false;
        hasAccelerometer = false;
        hasGyroscope = false;
    }
    if (joystick)
    {
        SDL_JoystickClose(joystick);
        joystick = nullptr;
    }
}


// distinguish between left and right modifier keys (Ctrl, Alt, Shift)
// Qt provides no real cross-platform way to do this, so here we go
// for Windows and Linux we can distinguish via scancodes (but both
// provide different scancodes)
bool isRightModKey(QKeyEvent* event)
{
#ifdef __WIN32__
    quint32 scan = event->nativeScanCode();
    return (scan == 0x11D || scan == 0x138 || scan == 0x36);
#elif __APPLE__
    quint32 scan = event->nativeVirtualKey();
    return (scan == 0x36 || scan == 0x3C || scan == 0x3D || scan == 0x3E);
#else
    quint32 scan = event->nativeScanCode();
    return (scan == 0x69 || scan == 0x6C || scan == 0x3E);
#endif
}

int getEventKeyVal(QKeyEvent* event)
{
    int key = event->key();
    int mod = event->modifiers();
    bool ismod = (key == Qt::Key_Control ||
                  key == Qt::Key_Alt ||
                  key == Qt::Key_AltGr ||
                  key == Qt::Key_Shift ||
                  key == Qt::Key_Meta);

    if (!ismod)
        key |= mod;
    else if (isRightModKey(event))
        key |= (1<<31);

    return key;
}


void EmuInstance::onKeyPress(QKeyEvent* event)
{
    int keyHK = getEventKeyVal(event);
    int keyKP = keyHK;
    if (event->modifiers() != Qt::KeypadModifier)
        keyKP &= ~event->modifiers();

    for (int i = 0; i < 12; i++)
        if (keyKP == keyMapping[i])
            keyInputMask &= ~(1<<i);

    for (int i = 0; i < HK_MAX; i++)
        if (keyHK == hkKeyMapping[i])
            keyHotkeyMask |= (1<<i);
}

void EmuInstance::onKeyRelease(QKeyEvent* event)
{
    int keyHK = getEventKeyVal(event);
    int keyKP = keyHK;
    if (event->modifiers() != Qt::KeypadModifier)
        keyKP &= ~event->modifiers();

    for (int i = 0; i < 12; i++)
        if (keyKP == keyMapping[i])
            keyInputMask |= (1<<i);

    for (int i = 0; i < HK_MAX; i++)
        if (keyHK == hkKeyMapping[i])
            keyHotkeyMask &= ~(1<<i);
}

void EmuInstance::keyReleaseAll()
{
    keyInputMask = 0xFFF;
    keyHotkeyMask = 0;
}

bool EmuInstance::joystickButtonDown(int val)
{
    if (val == -1) return false;

    bool hasbtn = ((val & 0xFFFF) != 0xFFFF);

    if (hasbtn)
    {
        if (val & 0x100)
        {
            int hatnum = (val >> 4) & 0xF;
            int hatdir = val & 0xF;
            Uint8 hatval = SDL_JoystickGetHat(joystick, hatnum);

            bool pressed = false;
            if      (hatdir == 0x1) pressed = (hatval & SDL_HAT_UP);
            else if (hatdir == 0x4) pressed = (hatval & SDL_HAT_DOWN);
            else if (hatdir == 0x2) pressed = (hatval & SDL_HAT_RIGHT);
            else if (hatdir == 0x8) pressed = (hatval & SDL_HAT_LEFT);

            if (pressed) return true;
        }
        else
        {
            int btnnum = val & 0xFFFF;
            Uint8 btnval = SDL_JoystickGetButton(joystick, btnnum);

            if (btnval) return true;
        }
    }

    if (val & 0x10000)
    {
        int axisnum = (val >> 24) & 0xF;
        int axisdir = (val >> 20) & 0xF;
        Sint16 axisval = SDL_JoystickGetAxis(joystick, axisnum);

        switch (axisdir)
        {
            case 0: // positive
                if (axisval > 16384) return true;
                break;

            case 1: // negative
                if (axisval < -16384) return true;
                break;

            case 2: // trigger
                if (axisval > 0) return true;
                break;
        }
    }

    return false;
}

#ifdef _WIN32
void EmuInstance::hostedDownloadKey(QKeyEvent* event, bool pressed)
{
    const auto key = getEventKeyVal(event);
    for (unsigned i = 0; i < 12; ++i)
    {
        if (keyMapping[i] != key) continue;
        if (pressed) hostedKeys &= ~(1 << i);
        else hostedKeys |= 1 << i;
    }
    event->accept();
}

melonDS::u16 EmuInstance::hostedDownloadKeys()
{
    SDL_LockMutex(joyMutex.get());
    const auto mask = hostedKeys & joyInputMask;
    SDL_UnlockMutex(joyMutex.get());
    return mask;
}
#endif

std::pair<melonDS::u32, SDL_JoystickID> EmuInstance::controllerNavigationInput()
{
    SDL_LockMutex(joyMutex.get());
    // Read buttons and device identity from the same controller. The gameplay
    // mask can still describe the previous device on the first reconnect poll.
    u32 buttons = 0;
    const auto device = joystick ? SDL_JoystickInstanceID(joystick) : -1;
    if (joystick)
    {
        for (int key = 0; key < 12; ++key)
        {
            if (key >= 4 && key < 8) continue;
            const bool pressed = controller && useStandardGamepad && joyMapping[key] == -1
                ? SDL_GameControllerGetButton(controller, StandardGamepadButtons[key]) != 0
                : joystickButtonDown(joyMapping[key]);
            if (pressed) buttons |= 1 << key;
        }
    }
    if (controller)
    {
        for (const auto [button, key] : {
                std::pair{SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 4},
                std::pair{SDL_CONTROLLER_BUTTON_DPAD_LEFT, 5},
                std::pair{SDL_CONTROLLER_BUTTON_DPAD_UP, 6},
                std::pair{SDL_CONTROLLER_BUTTON_DPAD_DOWN, 7}})
            if (SDL_GameControllerGetButton(controller, button)) buttons |= 1 << key;
    }
    else if (joystick)
    {
        for (int key = 4; key < 8; ++key)
            if ((joyMapping[key] & 0xFFFF) != 0xFFFF && joystickButtonDown(joyMapping[key] & 0xFFFF))
                buttons |= 1 << key;
    }
    if ((keyHotkeyMask & (1 << HK_HotSwapGBACart)) ||
        (joystick && joystickButtonDown(hkJoyMapping[HK_HotSwapGBACart]))) buttons |= 1 << 12;
    SDL_UnlockMutex(joyMutex.get());
    return {buttons, device};
}

void EmuInstance::inputProcess()
{
    SDL_LockMutex(joyMutex.get());
    int remote_index = -1;
    if (DoubleShot::SelectController(this, joystick, remote_index))
    {
        closeJoystick();
        joystickID = remote_index;
        openJoystick();
    }
    SDL_JoystickUpdate();

    if (joystick && !SDL_JoystickGetAttached(joystick))
        closeJoystick();
    if (!joystick && (SDL_NumJoysticks() > 0))
    {
        openJoystick();
    }

    joyInputMask = 0xFFF;
    if (joystick)
    {
        for (int i = 0; i < 12; i++)
        {
            const bool pressed = controller && useStandardGamepad && joyMapping[i] == -1
                ? SDL_GameControllerGetButton(controller, StandardGamepadButtons[i]) != 0
                : joystickButtonDown(joyMapping[i]);
            if (pressed)
                joyInputMask &= ~(1 << i);
        }
    }

    inputMask = keyInputMask & joyInputMask;

    joyHotkeyMask = 0;
    if (joystick)
    {
        for (int i = 0; i < HK_MAX; i++)
            if (joystickButtonDown(hkJoyMapping[i]))
                joyHotkeyMask |= (1 << i);
    }

    hotkeyMask = keyHotkeyMask | joyHotkeyMask;
    hotkeyPress = hotkeyMask & ~lastHotkeyMask;
    hotkeyRelease = lastHotkeyMask & ~hotkeyMask;
    lastHotkeyMask = hotkeyMask;
    SDL_UnlockMutex(joyMutex.get());
}

void EmuInstance::touchScreen(int x, int y)
{
    touchX = x;
    touchY = y;
    isTouching = true;
}

void EmuInstance::applyTouchInput()
{
    const auto* cart = nds->GetGBACart();
    if (isTouching || !cart || cart->Type() != GBACart::GuitarGrip)
    {
        guitarStrumStep = pendingGuitarStrum = 0;
        if (isTouching) nds->TouchScreen(touchX, touchY);
        else nds->ReleaseScreen();
        return;
    }

    if (hotkeyPressed(HK_GuitarGripStrumUp)) pendingGuitarStrum = -1;
    if (hotkeyPressed(HK_GuitarGripStrumDown)) pendingGuitarStrum = 1;
    if (guitarStrumStep == 0 && pendingGuitarStrum)
    {
        guitarStrumDirection = pendingGuitarStrum;
        pendingGuitarStrum = 0;
        guitarStrumStep = 3;
    }

    // On Tour displays the DS on its side. Sweep across the middle of the
    // touch screen in DS coordinates, then lift before the next strum.
    if (guitarStrumStep > 1)
    {
        const int offset = guitarStrumStep == 3 ? -40 : 40;
        nds->TouchScreen(128 + offset * guitarStrumDirection, 96);
    }
    else nds->ReleaseScreen();

    if (guitarStrumStep) --guitarStrumStep;
}

void EmuInstance::releaseScreen()
{
    isTouching = false;
}
