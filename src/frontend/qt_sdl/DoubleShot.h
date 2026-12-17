// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <SDL2/SDL.h>
class QMenu;
class QWidget;
class EmuInstance;
namespace DoubleShot {
#ifdef MELONDSX_DOUBLE_SHOT
void Install(QMenu&, QWidget&, EmuInstance&);
bool Connected();
bool Owns(EmuInstance*);
void Pump();
void SetScreenRotation(int);
bool SelectController(EmuInstance*,SDL_Joystick*,int& index);
bool IsController(SDL_Joystick*);
bool IsRemoteIndex(int index);
void Video(const uint32_t*,int width,int height,int stride,bool rgba=false);
bool VideoDue();
void Audio(const int16_t*,int frames,int rate,int playbackFrames=0);
// -1: remote disconnected (local input allowed); 0: waiting; >0: real samples.
int Microphone(int16_t*,int samples);
float Motion(int type);
void CameraUsers(int delta);
bool Camera(uint32_t*,int width,int height,bool yuv,bool flip);
bool Verify();
bool VerifyMicrophone();
bool VerifyMicrophoneWire(const char* report);
#else
inline void Install(QMenu&, QWidget&, EmuInstance&) {}
inline bool Connected() { return false; }
inline bool Owns(EmuInstance*) { return false; }
inline void Pump() {}
inline void SetScreenRotation(int) {}
inline bool SelectController(EmuInstance*, SDL_Joystick*, int&) { return false; }
inline bool IsController(SDL_Joystick*) { return false; }
inline bool IsRemoteIndex(int) { return false; }
inline void Video(const uint32_t*, int, int, int, bool=false) {}
inline bool VideoDue() { return false; }
inline void Audio(const int16_t*, int, int, int=0) {}
inline int Microphone(int16_t*, int) { return -1; }
inline float Motion(int) { return 0.0f; }
inline void CameraUsers(int) {}
inline bool Camera(uint32_t*, int, int, bool, bool) { return false; }
inline bool Verify() { return false; }
inline bool VerifyMicrophone() { return false; }
inline bool VerifyMicrophoneWire(const char*) { return false; }
#endif
}
