// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "arcium/ui/browser/browser_command.h"

#include "arcium/ui/browser/browser_sidebar_controller.h"
#include "arcium/ui/browser/tab_commands.h"
#include "chrome/app/chrome_command_ids.h"

namespace arcium {

bool HandleBrowserCommand(BrowserWindowInterface* browser, int command_id) {
  switch (command_id) {
    case IDC_NEW_TAB:
      return HandleNewTabCommand(browser);
    case IDC_FOCUS_LOCATION:
      return HandleFocusLocationCommand(browser);
    // The commands that walk the whole tab strip. Listed here rather than
    // left to HandleTabCommand's own refusal, so a command Arcium does not
    // own does no work before Chromium runs it.
    case IDC_CLOSE_TAB:
    case IDC_SELECT_NEXT_TAB:
    case IDC_SELECT_PREVIOUS_TAB:
    case IDC_CYCLE_TO_NEXT_TAB:
    case IDC_CYCLE_TO_PREV_TAB:
    case IDC_MOVE_TAB_NEXT:
    case IDC_MOVE_TAB_PREVIOUS:
    case IDC_SELECT_TAB_0:
    case IDC_SELECT_TAB_1:
    case IDC_SELECT_TAB_2:
    case IDC_SELECT_TAB_3:
    case IDC_SELECT_TAB_4:
    case IDC_SELECT_TAB_5:
    case IDC_SELECT_TAB_6:
    case IDC_SELECT_TAB_7:
    case IDC_SELECT_LAST_TAB:
    case IDC_WINDOW_CLOSE_TABS_TO_RIGHT:
    case IDC_WINDOW_CLOSE_OTHER_TABS:
      return HandleTabCommand(browser, command_id);
    default:
      return false;
  }
}

}  // namespace arcium
