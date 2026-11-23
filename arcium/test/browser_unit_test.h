// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ARCIUM_TEST_BROWSER_UNIT_TEST_H_
#define ARCIUM_TEST_BROWSER_UNIT_TEST_H_

#include <memory>

#include "base/memory/raw_ptr.h"
// Browser and TestBrowserWindow come with this header, as they came with
// browser_with_test_window_test.h before 158; the fixtures rely on both.
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/test/base/browser_with_test_window_test.h"
#include "chrome/test/base/test_browser_window.h"

class BrowserWindow;
class GURL;
class Profile;

namespace arcium::test {

// Chromium 158 took the Browser out of BrowserWithTestWindowTest, whose tests
// are now meant to need none. Arcium's model and adapter tests are written
// against a tab strip that a Browser owns, so this puts back what the base
// class used to provide, and nothing more: a Browser over a test window,
// created in SetUp and closed in TearDown, a way to add a tab, and a second
// Browser on demand. It uses the factory Chromium keeps for browser unit
// tests that predate the change.
class BrowserUnitTest : public BrowserWithTestWindowTest {
 public:
  using BrowserWithTestWindowTest::BrowserWithTestWindowTest;
  ~BrowserUnitTest() override;

  void SetUp() override;
  void TearDown() override;

 protected:
  Browser* browser() const { return browser_.get(); }
  BrowserWindow* window() const { return window_; }

  // The window SetUp gives browser(). A fixture overrides this to watch what
  // the browser asks of its window.
  virtual std::unique_ptr<BrowserWindow> CreateBrowserWindow();

  // Opens `url` in a new foreground tab at index 0 and commits it.
  void AddTab(Browser* browser, const GURL& url);

  // Commits `url` in browser()'s active tab.
  void NavigateAndCommitActiveTab(const GURL& url);

  // A second Browser of `type` on `profile`, over a test window of its own.
  std::unique_ptr<Browser> CreateBrowser(Profile* profile,
                                         BrowserWindowInterface::Type type,
                                         bool hosted_app);

 private:
  raw_ptr<BrowserWindow> window_ = nullptr;
  std::unique_ptr<Browser> browser_;
};

}  // namespace arcium::test

#endif  // ARCIUM_TEST_BROWSER_UNIT_TEST_H_
