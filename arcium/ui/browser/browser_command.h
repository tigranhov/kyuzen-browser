// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ARCIUM_UI_BROWSER_BROWSER_COMMAND_H_
#define ARCIUM_UI_BROWSER_BROWSER_COMMAND_H_

class BrowserWindowInterface;

namespace arcium {

// Hook target for every browser command (patch 0090), called after Chromium
// has found the command enabled and before it runs it. Cmd+T and Cmd+L open
// the command box, and the tab commands keep to the space on screen; see
// HandleNewTabCommand, HandleFocusLocationCommand and HandleTabCommand.
//
// True when Arcium handled `command_id` and Chromium must not. It sits ahead
// of both of Chromium's ways to run a command, its command switch and, since
// 158, its actions, which run the same commands without the switch.
bool HandleBrowserCommand(BrowserWindowInterface* browser, int command_id);

}  // namespace arcium

#endif  // ARCIUM_UI_BROWSER_BROWSER_COMMAND_H_
