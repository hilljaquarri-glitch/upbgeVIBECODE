/*
 * ***** BEGIN GPL LICENSE BLOCK *****
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * ***** END GPL LICENSE BLOCK *****
 */

/** \file gameengine/Ketsji/KX_PreciseSleep.cpp
 *  \ingroup ketsji
 */

#include "KX_PreciseSleep.h"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#    define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#  endif
#else
#  include <chrono>
#  include <thread>
#endif

void KX_PreciseSleep(double seconds)
{
  if (seconds <= 0.0) {
    return;
  }
#ifdef _WIN32
  /* Windows 10 1803+: high resolution waitable timer (~0.5 ms accuracy) without changing the
   * global timer resolution. One timer per thread. */
  static thread_local HANDLE timer = CreateWaitableTimerExW(
      nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (timer) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(seconds * 1.0e7); /* relative, 100 ns units */
    if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, INFINITE);
      return;
    }
  }
  /* Older Windows: Sleep() granularity is usually ~15.6 ms, only use it when the wait is
   * clearly longer than that, otherwise just give the time slice away. */
  if (seconds > 0.017) {
    Sleep(static_cast<DWORD>((seconds - 0.016) * 1000.0));
  }
  else {
    SwitchToThread();
  }
#else
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
#endif
}
