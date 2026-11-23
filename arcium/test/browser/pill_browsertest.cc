// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The address bar behind the pill. It draws nothing of its own, and it is
// still there: the second test is the control, because everything the first
// one asserts is that things are hidden, which is also what hiding the whole
// bar would report.

#include <memory>
#include <optional>

#include "arcium/test/browser/sidebar_ui_browsertest_base.h"
#include "arcium/ui/sidebar/url_pill_view.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_view.h"
#include "chrome/browser/ui/views/permissions/chip/chip_controller.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/permissions/permission_request_enums.h"
#include "components/permissions/permission_request_manager.h"
#include "components/permissions/request_type.h"
#include "components/permissions/test/mock_permission_request.h"
#include "content/public/test/browser_test.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/events/test/test_event.h"
#include "ui/views/controls/button/image_button.h"
#include "ui/views/test/button_test_api.h"
#include "ui/views/view.h"

namespace arcium::test {
namespace {

using PillTest = SidebarUiTest;

LocationBarView* BarOf(BrowserWindowInterface* browser) {
  return BrowserView::GetBrowserViewForBrowser(browser)->GetLocationBarView();
}

IN_PROC_BROWSER_TEST_F(PillTest, TheBarBehindThePillDrawsNothingOfItsOwn) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title1.html")));

  LocationBarView* bar = BarOf(browser());
  ASSERT_TRUE(bar);
  // Still drawn: Chrome's password and page information bubbles anchor here,
  // and a bar that is not drawn sends them to the top of the window.
  EXPECT_TRUE(bar->IsDrawn());
  EXPECT_EQ(nullptr, bar->GetBackground());
  for (views::View* child : bar->children()) {
    EXPECT_FALSE(child->GetVisible())
        << "a hosted bar shows nothing at rest: " << child->GetClassName();
  }
}

IN_PROC_BROWSER_TEST_F(PillTest, APermissionRequestStillHasSomewhereToAppear) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title1.html")));

  // The prompt is only raised for a window the user is looking at, so an
  // inactive window makes this test say the chip is missing when nothing
  // asked for it yet.
  browser()->GetWindow()->Activate();
  ui_test_utils::WaitForBrowserSetLastActive(browser());

  content::WebContents* contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  permissions::PermissionRequestManager* manager =
      permissions::PermissionRequestManager::FromWebContents(contents);
  ASSERT_TRUE(manager);
  // With a gesture, because that is what decides the shape of the prompt: a
  // request the user asked for is a chip in the bar, and one that arrived on
  // its own is a bubble that needs no room there. The chip is the case this
  // test exists for, since the chip is what the bar has to stay drawn to
  // hold.
  manager->AddRequest(contents->GetPrimaryMainFrame(),
                      std::make_unique<permissions::MockPermissionRequest>(
                          permissions::RequestType::kGeolocation,
                          permissions::PermissionRequestGestureType::GESTURE));
  // Raised on a later turn, not inside AddRequest.
  base::RunLoop().RunUntilIdle();

  LocationBarView* bar = BarOf(browser());
  // Asked of the controller that owns the chip rather than by looking for a
  // visible child: the chip is the bar's own answer to "where does a request
  // appear", and a visible child could be anything.
  EXPECT_TRUE(bar->GetChipController()->IsPermissionPromptChipVisible())
      << "the request has nowhere to appear";
  // And the pill stands aside for it.
  EXPECT_FALSE(Pill()->extensions_button_for_testing()->GetVisible());
}

IN_PROC_BROWSER_TEST_F(PillTest, ItSaysWhereYouAre) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("a.test", "/title1.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), url));
  // The port belongs in the pill -- localhost:3000 and localhost:8080 are two
  // different places -- and the test server picks a fresh one every run, so
  // the expectation is built from the address that was actually served rather
  // than written out. PillLabelTest.KeepsAPortAndAnAddress is where the rule
  // itself is stated.
  EXPECT_EQ(base::UTF8ToUTF16(base::StrCat({url.host(), ":", url.port()})),
            Pill()->label_for_testing());
}

IN_PROC_BROWSER_TEST_F(PillTest, AnInsecurePageWearsItsWarningUnasked) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("a.test", "/title1.html")));
  // The embedded server is plain http, which is what a warning is for.
  EXPECT_TRUE(Pill()->site_button_for_testing()->GetVisible());

  // The control: an internal page is not a website and must not be accused.
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://version")));
  EXPECT_FALSE(Pill()->site_button_for_testing()->GetVisible());
}

IN_PROC_BROWSER_TEST_F(PillTest, CopyPutsTheWholeAddressOnTheClipboard) {
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL url = embedded_test_server()->GetURL("a.test", "/title1.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), url));
  Pill()->SetRevealedForTesting(true);
  views::test::ButtonTestApi(Pill()->copy_button_for_testing())
      .NotifyClick(ui::test::TestEvent());
  // The read answers through a callback, which the platform clipboard runs
  // before it returns; the loop is there in case one day it does not.
  std::u16string clipboard;
  base::RunLoop loop;
  ui::Clipboard::GetForCurrentThread()->ReadText(
      ui::ClipboardBuffer::kCopyPaste, /*data_dst=*/std::nullopt,
      base::BindOnce(
          [](std::u16string* out, base::OnceClosure done,
             std::u16string result) {
            *out = std::move(result);
            std::move(done).Run();
          },
          &clipboard, loop.QuitClosure()));
  loop.Run();
  // The pill shows a domain; copy gives the address, which is the point of
  // having both.
  EXPECT_EQ(base::UTF8ToUTF16(url.spec()), clipboard);
}

IN_PROC_BROWSER_TEST_F(PillTest, TheSiteButtonOpensPageInformation) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("a.test", "/title1.html")));
  Pill()->SetRevealedForTesting(true);
  views::test::ButtonTestApi(Pill()->site_button_for_testing())
      .NotifyClick(ui::test::TestEvent());
  EXPECT_TRUE(PageInfoBubbleView::GetPageInfoBubbleForTesting(
      browser()->GetTabStripModel()->GetActiveWebContents()));
}

}  // namespace
}  // namespace arcium::test
