# SDL on X11: a drag cut when its press changes the focus

A report to SDL, drafted (engine slice 18, KR74) for the author to file. Not filed.

**SDL 3.4.2, X11 (GNOME 50's Xwayland), XInput2 on.** Two windows of one program. Press the
mouse in the one without the keyboard focus, call `SDL_CaptureMouse(true)` (or leave auto
capture on), and drag out of the window. Motion stops where the pointer leaves the window, and
comes again over the program's other window, as that window's. The release goes to whichever
window is under the pointer. Pressed in the window that has the focus, all of it arrives.

Traced at the calls: `SDL_WINDOW_MOUSE_CAPTURE` is set and `SDL_CaptureMouse` returns true, but
`XGrabPointer` is never called, since `X11_CaptureMouse` grabs only `if
(!data->xinput2_mouse_enabled || data->mouse_grabbed)` and leaves the pointer to the grab the
server gives a press. Then, the focus changing, SDL calls `XUngrabPointer`, which ends that
grab; likely from `SDL_OnWindowFocusGained`, through `SDL_UpdateWindowGrab` with the mouse not
grabbed (read, not stepped through).

Ten drags by a scripted pointer, 75 motions each: eight that changed the focus got 23 or 24 and
three leaves each; two that did not, 74. With `SDL_VIDEO_X11_XINPUT2=0`, all ten got 75. With an
`XIGrabDevice` of the program's own on the client pointer at the press, taken again after a
focus change, all ten got 75 with XInput2 on.

Either would do: no `XUngrabPointer` while a button is down or the window is captured; or
`X11_CaptureMouse` taking an XInput2 grab where the window's mouse is XInput2's.
