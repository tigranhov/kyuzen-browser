// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "arcium/browser/model/arcium_model.h"
#include "arcium/browser/model/arcium_profile.h"
#include "arcium/browser/profile_data.h"
#include "arcium/browser/profile_partition.h"
#include "arcium/browser/tab_space.h"
#include "arcium/test/browser/profile_browsertest_base.h"
#include "arcium/ui/browser/clear_data_warning.h"
#include "arcium/ui/browser/profile_actions.h"
#include "arcium/ui/browser/space_switcher.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/resource_coordinator/tab_lifecycle_unit_external.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/performance_manager/public/mojom/lifecycle.mojom.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/window_open_disposition.h"

namespace arcium::test {
namespace {

using ProfileLifecycleTest = ProfileBrowserTest;

// Counts every navigation a tab's main frame starts while it is alive. A
// reload is a navigation, so a tab that was left alone finishes with zero.
class NavigationCounter : public content::WebContentsObserver {
 public:
  explicit NavigationCounter(content::WebContents* contents)
      : content::WebContentsObserver(contents) {}

  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame()) {
      ++count_;
    }
  }

  int count() const { return count_; }

 private:
  int count_ = 0;
};

// Chromium throws a background tab away under memory pressure and builds a
// new contents for it; without the hook that contents is in the default
// partition, and the tab comes back logged out.
IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       ADiscardedTabComesBackInItsProfile) {
  ProfileId work_profile;
  const SpaceId work = AddSpaceOnNewProfile(u"Work", &work_profile);
  const GURL url = PageUrl("a.test", "one");
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  SetCookie(active(), "work");
  const int index = strip()->active_index();

  // A tab on screen is never discarded; leave it for another one.
  switcher()->SwitchTo(model()->default_space_id());

  resource_coordinator::TabLifecycleUnitExternal* unit =
      resource_coordinator::TabLifecycleUnitExternal::FromWebContents(
          strip()->GetWebContentsAt(index));
  ASSERT_TRUE(unit);
  ASSERT_TRUE(unit->DiscardTab(mojom::LifecycleUnitDiscardReason::PROACTIVE));

  content::WebContents* replacement = strip()->GetWebContentsAt(index);
  EXPECT_EQ(PartitionDomainForProfile(work_profile), PartitionOf(replacement));
  // The tag lives on the contents the discard just threw away. Without
  // carrying it over the tab reads as belonging to the model's first space:
  // it would be written to the session file under the wrong profile, and the
  // partition guard would send its next load into storage it never used.
  EXPECT_EQ(work, SpaceTagOf(replacement));

  // Back to the space the tab belongs to and on screen in it, the way a user
  // returns to a tab Chromium threw away. Whether a discarded tab is worth
  // reloading is Chromium's own decision, and here it keeps the entry it
  // already has rather than navigating again, so the page is asked for
  // directly instead of waiting on a reload that is never scheduled.
  switcher()->SwitchTo(work);
  strip()->ActivateTabAt(index);
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), url));
  EXPECT_EQ("who=work", ReadCookie(strip()->GetWebContentsAt(index)));
}

// Profiles belong to the browser, not to a window, so a change reaches
// every window's tabs.
IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       ChangingASpacesProfileReopensItsTabsEverywhere) {
  ProfileId work_profile;
  const SpaceId work = AddSpaceOnNewProfile(u"Work", &work_profile);
  const GURL url = PageUrl("a.test", "one");
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  SetCookie(active(), "work");
  const int index = strip()->active_index();
  content::WebContents* before = active();

  BrowserWindowInterface* second = CreateBrowser(browser()->GetProfile());
  SpaceSwitcher* second_switcher =
      SpaceSwitcher::FromTabStripModel(second->tab_strip_model());
  ASSERT_TRUE(second_switcher);
  second_switcher->SwitchTo(work);
  ui_test_utils::NavigateToURLWithDisposition(
      second, url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  const int second_index = second->tab_strip_model()->active_index();
  ASSERT_EQ(
      PartitionDomainForProfile(work_profile),
      PartitionOf(second->tab_strip_model()->GetWebContentsAt(second_index)));

  MoveSpaceToProfile(browser()->GetProfile(), work, DefaultProfileId());

  content::WebContents* after = strip()->GetWebContentsAt(index);
  EXPECT_NE(before, after);
  EXPECT_EQ("", PartitionOf(after));
  EXPECT_EQ(work, switcher()->SpaceOfTabAt(index));
  ASSERT_TRUE(content::WaitForLoadStop(after));
  EXPECT_EQ(url, after->GetLastCommittedURL());
  // Logged out, because Default has never seen this site.
  EXPECT_EQ("", ReadCookie(after));
  EXPECT_EQ("", PartitionOf(
                    second->tab_strip_model()->GetWebContentsAt(second_index)));
}

IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       ClearingOneProfileLeavesTheOthersAlone) {
  const GURL url = PageUrl("a.test", "one");
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* default_tab = active();
  SetCookie(default_tab, "default");

  ProfileId work_profile;
  AddSpaceOnNewProfile(u"Work", &work_profile);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* work_tab = active();
  SetCookie(work_tab, "work");

  ProfileId home_profile;
  AddSpaceOnNewProfile(u"Home", &home_profile);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* home_tab = active();
  SetCookie(home_tab, "home");

  // Decision 8: clearing does not reload anything, as Chrome's own clear does
  // not. These three watch for that directly. An address assertion cannot,
  // because a reload lands on the same address and would satisfy it.
  NavigationCounter work_navigations(work_tab);
  NavigationCounter home_navigations(home_tab);
  NavigationCounter default_navigations(default_tab);

  base::RunLoop loop;
  ClearArciumProfileData(browser()->GetProfile(), work_profile,
                         loop.QuitClosure());
  loop.Run();

  // Each of these is a round trip to the tab's renderer, so a navigation the
  // clear had set in motion has had its chance to start before the counts are
  // read below.
  EXPECT_EQ("", ReadCookie(work_tab));
  EXPECT_EQ("who=home", ReadCookie(home_tab));
  EXPECT_EQ("who=default", ReadCookie(default_tab));

  EXPECT_EQ(0, work_navigations.count());
  EXPECT_EQ(0, home_navigations.count());
  EXPECT_EQ(0, default_navigations.count());
  EXPECT_EQ(url, work_tab->GetLastCommittedURL());
}

// The half of A3.3 a person was meant to watch in Activity Monitor. Two
// spaces on different profiles, both signed in and showing a page, and a
// third space on a third profile that nobody has opened: switching between
// them must cost nothing at all. A background space does no work, so no
// process appears for a profile whose tabs are not loaded, and no tab that
// was left alone is sent anywhere.
IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       SwitchingSpacesAddsNoProcessAndStartsNoLoad) {
  const GURL url = PageUrl("a.test", "one");
  const SpaceId personal = model()->default_space_id();
  switcher()->SwitchTo(personal);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* personal_tab = active();
  SetCookie(personal_tab, "ada");

  ProfileId work_profile;
  const SpaceId work = AddSpaceOnNewProfile(u"Work", &work_profile);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* work_tab = active();
  SetCookie(work_tab, "grace");
  ASSERT_EQ(PartitionDomainForProfile(work_profile), PartitionOf(work_tab));

  // The space this row is really about: its own profile, and not one page
  // ever opened in it.
  ProfileId reading_profile;
  const SpaceId reading = AddSpaceOnNewProfile(u"Reading", &reading_profile);

  const int processes_before =
      content::RenderProcessHost::GetCurrentRenderProcessCountForTesting();
  NavigationCounter personal_navigations(personal_tab);
  NavigationCounter work_navigations(work_tab);

  for (int round = 0; round < 3; ++round) {
    switcher()->SwitchTo(personal);
    switcher()->SwitchTo(work);
    switcher()->SwitchTo(reading);
  }
  switcher()->SwitchTo(personal);

  // Each read is a round trip to that tab's renderer, so anything the
  // switching had set going has had its chance to start. They also say the
  // two logins are still separate and still there, which is what makes this
  // a measurement of an in-use browser rather than an idle one.
  EXPECT_EQ("who=ada", ReadCookie(personal_tab));
  EXPECT_EQ("who=grace", ReadCookie(work_tab));

  EXPECT_EQ(
      processes_before,
      content::RenderProcessHost::GetCurrentRenderProcessCountForTesting());
  EXPECT_EQ(0, personal_navigations.count());
  EXPECT_EQ(0, work_navigations.count());

  // Everything above says nothing happened, and a blind instrument says that
  // too. So ask for something that must happen: open a page in the space
  // nobody had opened, and the count has to move. Without this the whole test
  // would still pass with the counting wired to nothing.
  switcher()->SwitchTo(reading);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  EXPECT_EQ(PartitionDomainForProfile(reading_profile), PartitionOf(active()));
  EXPECT_GT(
      content::RenderProcessHost::GetCurrentRenderProcessCountForTesting(),
      processes_before);
  // And it really is a third set of logins, not either of the two that were
  // signed in while it sat in the background.
  EXPECT_EQ("", ReadCookie(active()));
}

IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       DeletingAProfileMovesItsSpacesAndLogsThemOut) {
  ProfileId work_profile;
  const SpaceId work = AddSpaceOnNewProfile(u"Work", &work_profile);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), PageUrl("a.test", "one"),
      WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  SetCookie(active(), "work");
  const int index = strip()->active_index();

  DeleteArciumProfile(browser()->GetProfile(), work_profile);

  EXPECT_EQ(1u, model()->profiles().size());
  EXPECT_EQ(DefaultProfileId(), model()->ProfileOfSpace(work));
  content::WebContents* after = strip()->GetWebContentsAt(index);
  EXPECT_EQ("", PartitionOf(after));
  ASSERT_TRUE(content::WaitForLoadStop(after));
  EXPECT_EQ("", ReadCookie(after));
}

// Regression test for the crash that made both delete-a-profile tests die
// about one run in six, at shutdown, on Chromium's
// "StoragePartitionMap is not shut down properly"
// (browser_context_impl.cc). Deleting a profile whose storage is open
// clears it and erases it afterwards, and the clear is answered later. When
// the browser goes before the clear is done, the answer arrives from inside
// the storage teardown -- destroying a partition hands back the replies the
// clear was still waiting on -- and the erase then rebuilt the storage map
// the teardown had just dropped.
//
// The rule that fixes it: once the browser context says it is going away,
// deleting a profile leaves its storage alone. Run here on the path that
// can be watched from outside, a profile nothing has opened, whose storage
// directory the erase deletes outright; the open-storage path takes the
// same decision in the same place, and is only visible by crashing.
IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       DeletingAProfileErasesNoStorageOnceTheBrowserIsGoing) {
  Profile* profile = browser()->GetProfile();
  const ProfileId work = model()->AddProfile(u"Work", /*color=*/1);
  const SpaceId space = model()->AddSpace(u"Work", work);
  ASSERT_FALSE(IsPartitionLoaded(profile, work));
  const base::FilePath directory = PartitionDirectory(profile->GetPath(), work);
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(
        base::CreateDirectory(directory.Append(FILE_PATH_LITERAL("def"))));
  }

  // What the browser does on its way out, before it tears the storage down.
  profile->NotifyWillBeDestroyed();

  DeleteArciumProfile(profile, work);
  // The erase reaches disk through the thread pool, so waiting for that is
  // what makes "nothing was erased" mean something. Not the whole browser's
  // idle: a context that has been told it is going away never reaches one.
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    base::ThreadPoolInstance::Get()->FlushForTesting();
  }

  // The model still changes -- that half is the user's decision, and it is
  // what the next launch's sweep reads to erase this storage.
  EXPECT_EQ(1u, model()->profiles().size());
  EXPECT_EQ(DefaultProfileId(), model()->ProfileOfSpace(space));
  base::ScopedAllowBlockingForTesting allow_blocking;
  EXPECT_TRUE(base::PathExists(directory));
}

IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest, DefaultCannotBeDeleted) {
  DeleteArciumProfile(browser()->GetProfile(), DefaultProfileId());
  EXPECT_EQ(1u, model()->profiles().size());
  EXPECT_EQ(DefaultProfileId(), model()->profiles()[0].id);
}

// Regression attempt for the crash the previous task fixed: a hidden tab
// whose space no longer names the profile its storage was built on, and
// whose reload is asked for from inside the very TabStripModel operation
// that shows it again. Before the fix, PartitionGuardThrottle relocated the
// page on the spot, from inside ActivateTabAt's own reentrancy guard, and
// TabStripModel::ReentrancyCheck CHECK-crashed the browser
// (tab_strip_model.cc:141). The fix posts the relocation instead
// (ReopenInRightStorage in partition_guard_throttle.cc). Reproducing the
// crash needs a real mismatch under a real in-strip reload: a manual
// SetNeedsReload() stands in for whichever seam left one pending, because
// two earlier attempts through Chromium's own discard found NeedsReload()
// already false (a discarded tab is not worth reloading on its own, so nothing
// ever starts a load to catch).
IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       AStorageMismatchThatReloadsFromInsideActivateSurvives) {
  ProfileId work_profile;
  const SpaceId work = AddSpaceOnNewProfile(u"Work", &work_profile);
  const GURL url = PageUrl("a.test", "one");
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  const int index = strip()->active_index();
  content::WebContents* contents = strip()->GetWebContentsAt(index);
  ASSERT_EQ(PartitionDomainForProfile(work_profile), PartitionOf(contents));

  // Off screen, the way a background tab of the space is when its profile
  // changes elsewhere.
  switcher()->SwitchTo(model()->default_space_id());

  // The model now disagrees with the storage the tab already holds -- as if
  // its space had changed profile without the tab having been reopened for
  // it yet.
  model()->SetSpaceProfile(work, DefaultProfileId());

  // Stands in for whatever would otherwise have left a reload pending; the
  // point under test is what happens when it fires from inside ActivateTabAt,
  // not how it came to be pending.
  contents->GetController().SetNeedsReload();

  // Shows the tab again, from inside a TabStripModel operation. If
  // NavigationControllerImpl::SetActive's own reload starts synchronously
  // here, the throttle cancels it and posts the relocation from the same
  // call stack; draining the queue after is what lets that posted task run
  // before this test goes looking for its result.
  switcher()->SwitchTo(work);
  strip()->ActivateTabAt(index);
  base::RunLoop().RunUntilIdle();

  // The browser is still standing. The cancelled reload leaves the original
  // tab showing what it already had, unchanged; the relocation opens the
  // same address in a tab of its own, the way any other new tab is made, so
  // that one is what should be sitting in the storage the space now names.
  content::WebContents* relocated = nullptr;
  for (int i = 0; i < strip()->count(); ++i) {
    content::WebContents* candidate = strip()->GetWebContentsAt(i);
    if (candidate != contents && candidate->GetVisibleURL() == url) {
      relocated = candidate;
      break;
    }
  }
  ASSERT_TRUE(relocated) << "the guard did not relocate the mismatched page";
  ASSERT_TRUE(content::WaitForLoadStop(relocated));
  EXPECT_EQ("", PartitionOf(relocated));
}

// The point of the warning's wider answer: it really does reach a space's
// own logins, which Chrome's own removal never touches.
IN_PROC_BROWSER_TEST_F(ProfileLifecycleTest,
                       ClearingEveryProfileReachesTheSpacesOwnLogins) {
  const GURL url = PageUrl("a.test", "one");
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* default_tab = active();
  SetCookie(default_tab, "default");

  ProfileId work_profile;
  AddSpaceOnNewProfile(u"Work", &work_profile);
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), url, WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP);
  content::WebContents* work_tab = active();
  SetCookie(work_tab, "work");

  SetClearDataWarningAnswerForTesting(true);
  bool removal_resumed = false;
  ASSERT_TRUE(AskWhichProfilesToClear(
      default_tab,
      base::BindLambdaForTesting([&] { removal_resumed = true; })));
  EXPECT_TRUE(removal_resumed);

  EXPECT_TRUE(
      base::test::RunUntil([&] { return ReadCookie(work_tab).empty(); }));
  // Default is Chrome's own removal's job, and that is what resumes here
  // rather than running inside this test.
  EXPECT_EQ("who=default", ReadCookie(default_tab));
  SetClearDataWarningAnswerForTesting(std::nullopt);
}

}  // namespace
}  // namespace arcium::test
