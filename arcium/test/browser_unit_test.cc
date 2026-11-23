// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "arcium/test/browser_unit_test.h"

#include <utility>

#include "base/run_loop.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_features.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/test_browser_window.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/gfx/geometry/rect.h"
#include "url/gurl.h"

namespace arcium::test {

namespace {

// The same parameters BrowserWithTestWindowTest::CreateBrowser used to build
// before Chromium 158 removed it, through the factory Chromium keeps for
// browser unit tests.
std::unique_ptr<Browser> CreateOwnedBrowser(Profile* profile,
                                            BrowserWindowInterface::Type type,
                                            bool hosted_app,
                                            BrowserWindow* window) {
  BrowserWindowCreateParams params(profile, /*from_user_gesture=*/true);
  if (hosted_app) {
    params = BrowserWindowCreateParams::CreateForApp(
        "Test", /*trusted_source=*/true, /*window_bounds=*/gfx::Rect(), profile,
        /*user_gesture=*/true);
  } else if (type == BrowserWindowInterface::TYPE_DEVTOOLS) {
    params = BrowserWindowCreateParams::CreateForDevTools(profile);
  } else {
    params.type = type;
  }
  params.window = window;
  // Chromium hands the browser back as its interface; every one it makes is
  // a Browser, which is what these tests are written against.
  std::unique_ptr<BrowserWindowInterface> owned =
      DeprecatedCreateOwnedBrowserWindowForTesting(std::move(params));
  return std::unique_ptr<Browser>(static_cast<Browser*>(owned.release()));
}

}  // namespace

BrowserUnitTest::~BrowserUnitTest() = default;

void BrowserUnitTest::SetUp() {
  BrowserWithTestWindowTest::SetUp();
  // No profile means a fixture that asked for none, and then no browser.
  if (!profile()) {
    return;
  }
  std::unique_ptr<BrowserWindow> window = CreateBrowserWindow();
  window_ = window.get();
  browser_ = CreateOwnedBrowser(profile(), BrowserWindowInterface::TYPE_NORMAL,
                                /*hosted_app=*/false, window.release());
}

void BrowserUnitTest::TearDown() {
  // Tasks some tests leave behind must run while the browser still exists.
  base::RunLoop().RunUntilIdle();
  window_ = nullptr;
  if (browser_) {
    browser_->tab_strip_model()->CloseAllTabs();
    browser_->GetFeatures().TearDownPreBrowserWindowDestruction();
    browser_.reset();
  }
  BrowserWithTestWindowTest::TearDown();
}

std::unique_ptr<BrowserWindow> BrowserUnitTest::CreateBrowserWindow() {
  return std::make_unique<TestBrowserWindow>();
}

void BrowserUnitTest::AddTab(Browser* browser, const GURL& url) {
  NavigateParams params(browser, url, ui::PAGE_TRANSITION_TYPED);
  params.tabstrip_index = 0;
  params.disposition = WindowOpenDisposition::kNewForegroundTab;
  Navigate(&params);
  CommitPendingLoad(&params.navigated_or_inserted_contents->GetController());
}

void BrowserUnitTest::NavigateAndCommitActiveTab(const GURL& url) {
  NavigateAndCommit(browser()->tab_strip_model()->GetActiveWebContents(), url);
}

std::unique_ptr<Browser> BrowserUnitTest::CreateBrowser(
    Profile* profile,
    BrowserWindowInterface::Type type,
    bool hosted_app) {
  return CreateOwnedBrowser(profile, type, hosted_app,
                            CreateBrowserWindow().release());
}

}  // namespace arcium::test
