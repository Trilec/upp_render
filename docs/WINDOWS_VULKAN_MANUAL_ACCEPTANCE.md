# Windows/Vulkan physical acceptance

Run `GpuUiGallery` on a physical Windows desktop. Record the GPU, driver, build and display scale for each check.

## AA and control input

Inspect animated circles, curves and text at normal viewing size. Check smooth
edges without missing pixels or clipping. AA is applied by the renderer; this
gallery has no AA toggle. View > Light / Dark changes the theme.
The default window opens Roles & states. Change profiles and roles, type into
both panes, open dropdowns/menus, switch tabs and scroll the range/status controls.
Use Colour picker > Color to inspect all six readouts and switch to CMYK; also
check Image, Micro picker and File browser. Run --scene-inspector for the
animated scene and GPU dialog; check the second window, focus, editing and resize.
Record defects separately by control and theme.

## Real OS IME

Open Text & IME in that controls dialog. Use Win+Space to select an installed
Japanese, Chinese or Korean IME. In both the single-line field and larger editor:
compose text, choose a candidate and Enter to commit; then start a new
composition and Escape to cancel. Check candidate placement near the caret,
single insertion, preserved existing text on cancel, selection and backspace.
Record input language and results for each editor. Generated composition tests
do not qualify this check. If no suitable IME is installed, record unavailable.

## Physical display scaling

Use Windows Settings > System > Display > Scale: 100%, 150%, 200%, where
available. Record every actual scale tested, text sharpness, clipping, popup
position, caret/IME placement and hit testing in the main and controls windows.
Separate live scale changes from appearance after starting at the selected scale.
The read-only U++ host requests system DPI awareness in CtrlLib/ChWin32.cpp
(SetProcessDpiAwareness(1)); per-monitor dynamic scaling is not established.
A fresh launch may be needed for startup-scale checks. Moving both windows
between differently scaled monitors is a separate live-transition check;
do not count doubled application units as a physical DPI pass.
